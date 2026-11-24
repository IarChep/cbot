// shortcut: не собиралось и не тестировалось (нет Linux/WSL на машине разработки), проверить на Linux перед использованием
// shortcut: one waiter per socket at a time (EPOLLONESHOT); fine for request/response use, not for full-duplex
module;
#include <sys/socket.h>
#include <sys/epoll.h>
#include <poll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
module cbot.net.socket;
import std;
import cbot.error;
import cbot.core;
import cbot.core.linux;

namespace cbot::net {

namespace {

constexpr auto connect_timeout = std::chrono::seconds(15);

std::error_code sys_error(int code) { return {code, std::system_category()}; }

int epfd() { return int(reinterpret_cast<std::intptr_t>(event_loop::current().native_handle())); }

int open_socket(int family) {
  int s = ::socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
  if (s < 0) throw net_error("socket", sys_error(errno));
  return s;
}

void set_nodelay(int s) {
  int on = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
}

// Suspends until `fd` is readable/writable, the timeout expires or a stop is requested.
struct readiness {
  int fd;
  std::uint32_t events;
  std::chrono::milliseconds timeout;
  linux_::waiter w{};
  detail::promise_base* p = nullptr;
  bool timed_out = false;
  bool stopped = false;  // never resumed: the chain is destroyed by its interception point
  bool resumed = false;
  timer_id timer = 0;
  detail::stop_registration<readiness> stop;

  // a frame destroyed while suspended here: drop the epoll registration, the timer, a queued resume
  ~readiness() {
    if (!w.h || resumed || stopped) return;
    auto& loop = event_loop::current();
    if (w.fired) {
      loop.unschedule(w.h);
    } else {
      epoll_ctl(epfd(), EPOLL_CTL_DEL, fd, nullptr);
    }
    if (timer && !timed_out) loop.cancel_timer(timer);
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  void await_suspend(std::coroutine_handle<P> h) {
    w.h = h;
    p = detail::base_of(h);
    epoll_event e{};
    e.events = events | EPOLLONESHOT | EPOLLRDHUP;
    e.data.ptr = &w;
    if (epoll_ctl(epfd(), EPOLL_CTL_MOD, fd, &e) != 0) {
      if (errno != ENOENT || epoll_ctl(epfd(), EPOLL_CTL_ADD, fd, &e) != 0)
        throw net_error("epoll_ctl", sys_error(errno));
    }
    if (timeout.count() > 0)
      timer = event_loop::current().add_timer(event_loop::current().now() + timeout, [this] {
        if (w.fired) return;
        w.fired = true;
        timed_out = true;
        epoll_ctl(epfd(), EPOLL_CTL_DEL, fd, nullptr);
        event_loop::current().schedule(w.h);
      });
    if (auto tok = detail::token_of(h); tok.stop_possible()) stop.emplace(tok, detail::stop_hook<readiness>{this});
  }
  void on_stop() noexcept {
    if (w.fired) return;
    w.fired = true;
    stopped = true;
    epoll_ctl(epfd(), EPOLL_CTL_DEL, fd, nullptr);
    if (timer) event_loop::current().cancel_timer(timer);
    detail::schedule_stopped(p);
  }
  std::uint32_t await_resume() {
    resumed = true;
    stop.reset();
    if (timer && !timed_out) event_loop::current().cancel_timer(timer);
    if (timed_out) throw net_error("socket", std::make_error_code(std::errc::timed_out));
    return w.revents;
  }
};

}  // namespace

task<io> wait_fd(std::intptr_t fd, io want, std::chrono::milliseconds timeout) {
  std::uint32_t events = 0;
  if ((want & io::read) == io::read) events |= EPOLLIN;
  if ((want & io::write) == io::write) events |= EPOLLOUT;
  std::uint32_t got = co_await readiness{int(fd), events, timeout};
  if (got & (EPOLLERR | EPOLLHUP)) co_return want;  // the owner's next call reports it
  io out{};
  if (got & (EPOLLIN | EPOLLRDHUP | EPOLLPRI)) out = out | io::read;
  if (got & EPOLLOUT) out = out | io::write;
  co_return out & want;
}

task<std::vector<endpoint>> resolve(std::string host, std::uint16_t port) {
  co_return co_await run_blocking([host = std::move(host), port] {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    auto service = std::to_string(port);
    if (int r = getaddrinfo(host.c_str(), service.c_str(), &hints, &res))
      throw net_error(std::format("resolve {}: {}", host, gai_strerror(r)),
                      std::make_error_code(std::errc::host_unreachable));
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
  std::error_code last = std::make_error_code(std::errc::host_unreachable);
  for (auto& ep : eps) {
    auto* sa = reinterpret_cast<const sockaddr*>(ep.addr.data());
    tcp_socket sock(std::uintptr_t(open_socket(sa->sa_family)));
    int s = int(sock.native());
    if (::connect(s, sa, socklen_t(ep.len)) != 0) {
      if (errno != EINPROGRESS) {
        last = sys_error(errno);
        continue;
      }
      try {
        co_await readiness{s, EPOLLOUT, connect_timeout};
      } catch (const net_error& e) {
        last = e.code;
        continue;
      }
      int err = 0;
      socklen_t len = sizeof err;
      getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
      if (err) {
        last = sys_error(err);
        continue;
      }
    }
    set_nodelay(s);
    co_return sock;
  }
  throw net_error(std::format("connect {}:{}", host, port), last);
}

task<std::size_t> tcp_socket::read(std::span<char> buf) {
  int s = int(s_);
  for (;;) {
    auto n = ::recv(s, buf.data(), buf.size(), 0);
    if (n >= 0) co_return std::size_t(n);
    if (errno == EINTR) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) throw net_error("recv", sys_error(errno));
    co_await readiness{s, EPOLLIN, timeout_};
  }
}

task<void> tcp_socket::write_all(std::string_view data) {
  int s = int(s_);
  while (!data.empty()) {
    auto n = ::send(s, data.data(), data.size(), MSG_NOSIGNAL);
    if (n >= 0) {
      data.remove_prefix(std::size_t(n));
      continue;
    }
    if (errno == EINTR) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) throw net_error("send", sys_error(errno));
    co_await readiness{s, EPOLLOUT, timeout_};
  }
}

bool tcp_socket::idle_alive() const noexcept {
  if (s_ == invalid) return false;
  pollfd p{int(s_), POLLIN, 0};
  return ::poll(&p, 1, 0) == 0;  // readable (EOF/data) or error = not reusable
}

void tcp_socket::close() noexcept {
  if (s_ != invalid) ::close(int(std::exchange(s_, invalid)));  // close() also drops it from epoll
}

tcp_listener tcp_listener::bind(std::string host, std::uint16_t port) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICHOST | AI_PASSIVE;  // numeric only: no blocking DNS on the loop
  addrinfo* res = nullptr;
  auto service = std::to_string(port);
  if (int r = getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &res))
    throw net_error(std::format("bind address {}: {}", host, gai_strerror(r)),
                    std::make_error_code(std::errc::invalid_argument));
  std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(res, &freeaddrinfo);

  tcp_listener l;
  l.family_ = res->ai_family;
  l.s_ = tcp_socket(std::uintptr_t(open_socket(res->ai_family)));
  int s = int(l.s_.native());
  int on = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
  if (::bind(s, res->ai_addr, res->ai_addrlen) != 0 || ::listen(s, SOMAXCONN) != 0)
    throw net_error(std::format("listen {}:{}", host, port), sys_error(errno));
  return l;
}

std::uint16_t tcp_listener::port() const {
  sockaddr_storage ss{};
  socklen_t len = sizeof ss;
  if (getsockname(int(s_.native()), reinterpret_cast<sockaddr*>(&ss), &len) != 0)
    throw net_error("getsockname", sys_error(errno));
  auto p = ss.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&ss)->sin6_port
                                    : reinterpret_cast<sockaddr_in*>(&ss)->sin_port;
  return ntohs(p);
}

task<tcp_socket> tcp_listener::accept() {
  int ls = int(s_.native());
  for (;;) {
    int c = ::accept4(ls, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (c >= 0) {
      set_nodelay(c);
      co_return tcp_socket(std::uintptr_t(c));
    }
    if (errno == EINTR || errno == ECONNABORTED) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) throw net_error("accept", sys_error(errno));
    co_await readiness{ls, EPOLLIN, std::chrono::milliseconds(0)};
  }
}

}  // namespace cbot::net
