module cbot.http.client;
import std;
import cbot.error;
import cbot.net;
import cbot.net.socket;
import cbot.tls;
import cbot.http.message;

namespace cbot::http {

namespace {

std::string host_header(const origin& o) {
  bool default_port = (o.tls && o.port == 443) || (!o.tls && o.port == 80);
  return default_port ? o.host : std::format("{}:{}", o.host, o.port);
}

template <class S>
net::task<std::size_t> read_some(S& s, std::span<char> buf) {
  co_return co_await std::visit([&](auto& x) { return x.read(buf); }, s);
}
template <class S>
net::task<void> write_some(S& s, std::string_view data) {
  co_await std::visit([&](auto& x) { return x.write_all(data); }, s);
}

}  // namespace

origin parse_origin(std::string_view url) {
  origin o;
  if (url.starts_with("https://")) {
    url.remove_prefix(8);
  } else if (url.starts_with("http://")) {
    url.remove_prefix(7);
    o.tls = false;
    o.port = 80;
  } else {
    throw http_error(std::format("unsupported URL '{}'", url));
  }
  url = url.substr(0, url.find('/'));
  if (auto colon = url.rfind(':'); colon != std::string_view::npos) {
    auto p = url.substr(colon + 1);
    if (std::from_chars(p.data(), p.data() + p.size(), o.port).ec != std::errc{})
      throw http_error(std::format("bad port in URL '{}'", url));
    url = url.substr(0, colon);
  }
  if (url.empty()) throw http_error("URL without host");
  o.host = std::string(url);
  return o;
}

net::task<std::unique_ptr<client::connection>> client::acquire(const origin& o, bool& reused) {
  auto& p = pools_[o];
  for (;;) {
    while (!p.idle.empty()) {
      auto c = std::move(p.idle.back());
      p.idle.pop_back();
      bool fresh = net::clock::now() - c->idle_since < idle_timeout;
      if (fresh && std::visit([](auto& s) { return s.idle_alive(); }, c->stream)) {
        reused = true;
        co_return c;
      }
      --p.open;  // closed by the peer or idle too long: drop it, don't gamble a request on it
    }
    if (p.open < max_conns_) break;
    struct wait_turn {
      pool& p;
      bool await_ready() const noexcept { return false; }
      void await_suspend(std::coroutine_handle<> h) { p.waiters.push_back(h); }
      void await_resume() const noexcept {}
    };
    co_await wait_turn{p};
  }
  ++p.open;
  reused = false;
  auto c = std::make_unique<connection>();
  try {
    auto sock = co_await net::tcp_socket::connect(o.host, o.port);
    sock.set_timeout(read_timeout);
    if (o.tls)
      c->stream = co_await tls::tls_stream::connect(std::move(sock), o.host, cfg_);
    else
      c->stream = std::move(sock);
  } catch (...) {
    c.reset();
    release(o, nullptr, false);
    throw;
  }
  co_return c;
}

void client::release(const origin& o, std::unique_ptr<connection> c, bool keep) {
  auto& p = pools_[o];
  if (keep && c) {
    c->idle_since = net::clock::now();
    p.idle.push_back(std::move(c));
  } else
    --p.open;
  if (!p.waiters.empty()) {
    auto h = p.waiters.front();
    p.waiters.pop_front();
    net::event_loop::current().schedule(h);
  }
}

net::task<response> client::exchange(connection& c, const origin& o, const request& req, attempt_state& st) {
  auto host = host_header(o);
  if (req.multipart) {
    co_await write_some(c.stream, serialize_head(req, host));
    for (auto piece : chunks(*req.multipart)) co_await write_some(c.stream, std::string_view(piece.data(), piece.size()));
  } else {
    co_await write_some(c.stream, serialize(req, host));
  }
  st.sent_all = true;

  c.buf.clear();
  std::array<char, 16 * 1024> tmp;
  response r;
  for (;;) {
    auto parsed = parse_response(c.buf, r, max_body);
    if (parsed) {
      c.buf.erase(0, *parsed);
      co_return r;
    }
    if (parsed.error() == parse_error::malformed) throw http_error("malformed HTTP response");
    if (parsed.error() == parse_error::too_large) throw http_error("HTTP response too large");
    auto n = co_await read_some(c.stream, tmp);
    if (n == 0)
      throw net_error("connection closed before the response completed",
                      std::make_error_code(std::errc::connection_reset));
    st.got_bytes = true;
    c.buf.append(tmp.data(), n);
  }
}

namespace {
bool idempotent(std::string_view method) {
  return method == "GET" || method == "HEAD" || method == "OPTIONS" || method == "PUT" || method == "DELETE";
}
}  // namespace

net::task<response> client::send(const origin& o, request req) {
  for (int attempt = 0;; ++attempt) {
    bool reused = false;
    auto c = co_await acquire(o, reused);
    attempt_state st;
    bool transport_failure = false;
    std::exception_ptr failure;
    try {
      auto r = co_await exchange(*c, o, req, st);
      auto conn = r.hdrs.find("connection");
      bool keep = conn == r.hdrs.end() || conn->second.find("close") == std::string::npos;
      release(o, std::move(c), keep);
      co_return r;
    } catch (const net_error&) {
      transport_failure = true;
      failure = std::current_exception();
    } catch (const tls_error&) {
      transport_failure = true;
      failure = std::current_exception();
    } catch (...) {
      failure = std::current_exception();
    }
    release(o, nullptr, false);  // a failed connection is never reused
    // resend only if it cannot run twice on the server: idempotent, or not fully sent
    bool retry = transport_failure && reused && attempt == 0 && !st.got_bytes &&
                 (idempotent(req.method) || !st.sent_all);
    if (!retry) std::rethrow_exception(failure);
  }
}

}  // namespace cbot::http
