module cbot.http.server;
import std;
import cbot.error;
import cbot.log;
import cbot.net;
import cbot.net.socket;
import cbot.http.message;

namespace cbot::http {

namespace {

response plain(int status, std::string_view reason) {
  response r{status, std::string(reason), {}, std::string(reason)};
  r.hdrs.emplace("content-type", "text/plain");
  return r;
}

}  // namespace

net::task<void> server::serve(net::tcp_listener& listener) {
  for (;;) {
    auto s = co_await listener.accept();
    net::spawn(session(std::move(s)));
  }
}

net::task<void> server::session(net::tcp_socket s) {
  s.set_timeout(idle_timeout);
  std::string buf;
  std::array<char, 16 * 1024> tmp;
  try {
    for (;;) {
      request req;
      auto parsed = parse_request(buf, req, max_body_);
      while (!parsed && parsed.error() == parse_error::incomplete) {
        auto n = co_await s.read(tmp);
        if (n == 0) co_return;  // client went away
        buf.append(tmp.data(), n);
        parsed = parse_request(buf, req, max_body_);
      }
      if (!parsed) {
        auto r = parsed.error() == parse_error::too_large ? plain(413, "Payload Too Large") : plain(400, "Bad Request");
        r.hdrs.insert_or_assign("connection", "close");
        co_await s.write_all(serialize(r));
        co_return;  // framing is unknown now: drop the connection
      }
      buf.erase(0, *parsed);

      bool close = false;
      if (auto c = req.hdrs.find("connection"); c != req.hdrs.end()) close = c->second.contains("close");
      response r;
      try {
        r = co_await h_(std::move(req));
      } catch (const std::exception& e) {
        log::exception(e);
        r = plain(500, "Internal Server Error");
      }
      co_await s.write_all(serialize(r));
      if (close) co_return;
    }
  } catch (const net_error& e) {
    log::debug("http session closed: {}", e.what());  // timeouts and resets are routine
  }
}

}  // namespace cbot::http
