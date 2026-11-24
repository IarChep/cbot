module;
#include "../../core/win/win32.h"
module cbot.net.socket;
import std;
import cbot.error;
import cbot.core;
import cbot.core.win;

namespace cbot::net {

namespace {

constexpr auto connect_timeout = std::chrono::seconds(15);

std::error_code wsa_error(int code) { return {code, std::system_category()}; }

void wsa_init() {
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA d;
    if (int r = WSAStartup(MAKEWORD(2, 2), &d)) throw net_error("WSAStartup", wsa_error(r));
  });
}

template <class Fn>
Fn load_extension(SOCKET s, GUID guid) {
  Fn fn = nullptr;
  DWORD bytes = 0;
  if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof guid, &fn, sizeof fn, &bytes,
               nullptr, nullptr) != 0)
    throw net_error("WSAIoctl(extension)", wsa_error(WSAGetLastError()));
  return fn;
}

SOCKET open_socket(int family) {
  wsa_init();
  SOCKET s = WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
  if (s == INVALID_SOCKET) throw net_error("WSASocket", wsa_error(WSAGetLastError()));
  auto iocp = static_cast<HANDLE>(event_loop::current().native_handle());
  if (!CreateIoCompletionPort(reinterpret_cast<HANDLE>(s), iocp, win::key_io, 0)) {
    auto e = GetLastError();
    closesocket(s);
    throw net_error("CreateIoCompletionPort(socket)", wsa_error(int(e)));
  }
  // immediate successes complete inline instead of queueing a packet
  SetFileCompletionNotificationModes(reinterpret_cast<HANDLE>(s),
                                     FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE);
  return s;
}

void set_nodelay(SOCKET s) {
  BOOL on = TRUE;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
}

// Awaits one overlapped operation. `start(ov, bytes)` returns 0 on immediate success,
// otherwise the WSA/Win32 error (WSA_IO_PENDING = in flight).
template <class Start>
struct overlapped_op {
  SOCKET s;
  std::chrono::milliseconds timeout;
  const char* what;
  Start start;
  win::io_op op{};
  DWORD bytes = 0;
  int err = 0;
  bool pending = false;
  bool timed_out = false;
  bool stopped = false;  // never resumed: the completion goes to the interception point instead
  bool resumed = false;
  detail::promise_base* p = nullptr;
  timer_id timer = 0;
  detail::stop_registration<overlapped_op> stop;

  // A frame destroyed while the operation is in flight: the kernel still writes op.ov and a
  // completion packet still names it. Cancel, wait until the kernel lets go of op.ov, and have the
  // loop drop the packet; a completion the loop already took only has its resume withdrawn.
  ~overlapped_op() {
    if (!pending || resumed) return;
    auto& loop = event_loop::current();
    if (timer && !timed_out) loop.cancel_timer(timer);  // its callback names this awaiter
    if (op.dequeued) {
      if (!stopped) loop.unschedule(op.h);  // stopped: op.h is the interception point, already running
      return;
    }
    CancelIoEx(reinterpret_cast<HANDLE>(s), &op.ov);
    DWORD n = 0, flags = 0;
    WSAGetOverlappedResult(s, &op.ov, &n, TRUE, &flags);  // returns once the operation is finished
    win::abandoned_ops.insert(&op.ov);
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  bool await_suspend(std::coroutine_handle<P> h) {
    op.h = h;
    p = detail::base_of(h);
    int r = start(&op.ov, &bytes);
    if (r == 0) return false;
    if (r != WSA_IO_PENDING && r != ERROR_IO_PENDING) {
      err = r;
      return false;
    }
    pending = true;
    if (timeout.count() > 0)
      timer = event_loop::current().add_timer(event_loop::current().now() + timeout, [this] {
        timed_out = true;
        CancelIoEx(reinterpret_cast<HANDLE>(s), &op.ov);
      });
    if (auto tok = detail::token_of(h); tok.stop_possible()) stop.emplace(tok, detail::stop_hook<overlapped_op>{this});
    return true;
  }
  // The kernel still owns op.ov until the completion (ERROR_OPERATION_ABORTED) arrives, so the
  // interception point is resumed by that completion: op.h is redirected to it.
  void on_stop() noexcept {
    if (stopped || timed_out || op.dequeued) return;
    stopped = true;
    auto r = detail::stopped_unwind(p);
    op.h = r ? r : std::noop_coroutine();
    CancelIoEx(reinterpret_cast<HANDLE>(s), &op.ov);
  }
  DWORD await_resume() {
    resumed = true;
    stop.reset();
    if (pending) {
      if (timer && !timed_out) event_loop::current().cancel_timer(timer);
      DWORD flags = 0;
      if (!WSAGetOverlappedResult(s, &op.ov, &bytes, FALSE, &flags)) err = WSAGetLastError();
    }
    if (timed_out) throw net_error(what, std::make_error_code(std::errc::timed_out));
    if (err) throw net_error(what, wsa_error(err));
    return bytes;
  }
};

template <class Start>
overlapped_op<Start> overlapped(SOCKET s, std::chrono::milliseconds timeout, const char* what, Start start) {
  return {s, timeout, what, std::move(start)};
}

}  // namespace

task<std::vector<endpoint>> resolve(std::string host, std::uint16_t port) {
  wsa_init();
  co_return co_await run_blocking([host = std::move(host), port] {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    auto service = std::to_string(port);
    if (int r = getaddrinfo(host.c_str(), service.c_str(), &hints, &res))
      throw net_error(std::format("resolve {}", host), wsa_error(r));
    std::vector<endpoint> out;
    for (auto* p = res; p; p = p->ai_next) {
      endpoint e;
      e.len = int(p->ai_addrlen);
      std::memcpy(e.addr.data(), p->ai_addr, p->ai_addrlen);
      out.push_back(e);
    }
    freeaddrinfo(res);
    return out;
  });
}

task<tcp_socket> tcp_socket::connect(std::string host, std::uint16_t port) {
  auto eps = co_await resolve(host, port);
  std::error_code last = wsa_error(WSAHOST_NOT_FOUND);
  for (auto& ep : eps) {
    auto* sa = reinterpret_cast<const sockaddr*>(ep.addr.data());
    tcp_socket sock(open_socket(sa->sa_family));
    auto s = static_cast<SOCKET>(sock.native());

    sockaddr_storage any{};
    any.ss_family = sa->sa_family;  // ConnectEx needs a bound socket
    if (::bind(s, reinterpret_cast<sockaddr*>(&any),
               sa->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in)) != 0) {
      last = wsa_error(WSAGetLastError());
      continue;
    }
    static auto connect_ex = load_extension<LPFN_CONNECTEX>(s, WSAID_CONNECTEX);
    try {
      co_await overlapped(s, connect_timeout, "connect", [&](OVERLAPPED* ov, DWORD* bytes) {
        return connect_ex(s, sa, ep.len, nullptr, 0, bytes, ov) ? 0 : WSAGetLastError();
      });
    } catch (const net_error& e) {
      last = e.code;
      continue;
    }
    setsockopt(s, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0);
    set_nodelay(s);
    co_return sock;
  }
  throw net_error(std::format("connect {}:{}", host, port), last);
}

task<std::size_t> tcp_socket::read(std::span<char> buf) {
  auto s = static_cast<SOCKET>(s_);
  co_return co_await overlapped(s, timeout_, "recv", [&](OVERLAPPED* ov, DWORD* bytes) {
    WSABUF b{ULONG(buf.size()), buf.data()};
    DWORD flags = 0;
    return WSARecv(s, &b, 1, bytes, &flags, ov, nullptr) == 0 ? 0 : WSAGetLastError();
  });
}

task<void> tcp_socket::write_all(std::string_view data) {
  auto s = static_cast<SOCKET>(s_);
  while (!data.empty()) {
    auto n = co_await overlapped(s, timeout_, "send", [&](OVERLAPPED* ov, DWORD* bytes) {
      WSABUF b{ULONG(std::min<std::size_t>(data.size(), 1u << 30)), const_cast<char*>(data.data())};
      return WSASend(s, &b, 1, bytes, 0, ov, nullptr) == 0 ? 0 : WSAGetLastError();
    });
    data.remove_prefix(n);
  }
}

// ponytail: a pool thread blocks in WSAPoll for the wait (not cancellable: a stop waits for readiness
// or the timeout); an AFD-poll registration on the IOCP if Windows database drivers ever matter.
task<io> wait_fd(std::intptr_t fd, io want, std::chrono::milliseconds timeout) {
  short events = 0;
  if ((want & io::read) == io::read) events |= POLLRDNORM;
  if ((want & io::write) == io::write) events |= POLLWRNORM;
  short got = co_await offload([fd, events, timeout] {
    WSAPOLLFD p{SOCKET(fd), events, 0};
    int n = WSAPoll(&p, 1, timeout.count() > 0 ? int(timeout.count()) : -1);
    if (n == 0) return short(-1);
    return p.revents;
  });
  if (got == -1) throw net_error("socket", std::make_error_code(std::errc::timed_out));
  if (got & (POLLERR | POLLHUP | POLLNVAL)) co_return want;
  io out{};
  if (got & POLLRDNORM) out = out | io::read;
  if (got & POLLWRNORM) out = out | io::write;
  co_return out & want;
}

bool tcp_socket::idle_alive() const noexcept {
  if (s_ == invalid) return false;
  WSAPOLLFD p{static_cast<SOCKET>(s_), POLLRDNORM, 0};
  return WSAPoll(&p, 1, 0) == 0;  // readable (EOF/data) or error = not reusable
}

void tcp_socket::close() noexcept {
  if (s_ != invalid) closesocket(static_cast<SOCKET>(std::exchange(s_, invalid)));
}

tcp_listener tcp_listener::bind(std::string host, std::uint16_t port) {
  wsa_init();
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICHOST | AI_PASSIVE;  // numeric only: no blocking DNS on the loop
  addrinfo* res = nullptr;
  auto service = std::to_string(port);
  if (int r = getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &res))
    throw net_error(std::format("bind address {}", host), wsa_error(r));
  std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(res, &freeaddrinfo);

  tcp_listener l;
  l.family_ = res->ai_family;
  l.s_ = tcp_socket(open_socket(res->ai_family));
  auto s = static_cast<SOCKET>(l.s_.native());
  BOOL on = TRUE;
  setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on);
  if (::bind(s, res->ai_addr, int(res->ai_addrlen)) != 0 || ::listen(s, SOMAXCONN) != 0)
    throw net_error(std::format("listen {}:{}", host, port), wsa_error(WSAGetLastError()));
  return l;
}

std::uint16_t tcp_listener::port() const {
  sockaddr_storage ss{};
  int len = sizeof ss;
  if (getsockname(static_cast<SOCKET>(s_.native()), reinterpret_cast<sockaddr*>(&ss), &len) != 0)
    throw net_error("getsockname", wsa_error(WSAGetLastError()));
  auto p = ss.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&ss)->sin6_port
                                    : reinterpret_cast<sockaddr_in*>(&ss)->sin_port;
  return ntohs(p);
}

task<tcp_socket> tcp_listener::accept() {
  auto ls = static_cast<SOCKET>(s_.native());
  tcp_socket client(open_socket(family_));
  auto cs = static_cast<SOCKET>(client.native());
  static auto accept_ex = load_extension<LPFN_ACCEPTEX>(ls, WSAID_ACCEPTEX);
  constexpr DWORD addr_len = sizeof(sockaddr_storage) + 16;
  std::array<char, 2 * addr_len> addrs;
  co_await overlapped(ls, std::chrono::milliseconds(0), "accept", [&](OVERLAPPED* ov, DWORD* bytes) {
    return accept_ex(ls, cs, addrs.data(), 0, addr_len, addr_len, bytes, ov) ? 0 : WSAGetLastError();
  });
  setsockopt(cs, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, reinterpret_cast<const char*>(&ls), sizeof ls);
  set_nodelay(cs);
  co_return client;
}

}  // namespace cbot::net
