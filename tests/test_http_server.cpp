import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.http.server;
import cbot.testing;

using namespace cbot;
using namespace cbot::net;
using namespace cbot::http;

// Sends raw bytes on a fresh connection and returns the status code of the reply (0 = none).
task<int> raw(std::uint16_t port, std::string bytes) {
  auto s = co_await tcp_socket::connect("127.0.0.1", port);
  co_await s.write_all(bytes);
  std::string buf;
  std::array<char, 4096> tmp;
  response r;
  for (;;) {
    auto p = parse_response(buf, r, 1 << 20);
    if (p) co_return r.status;
    auto n = co_await s.read(tmp);
    if (n == 0) co_return 0;
    buf.append(tmp.data(), n);
  }
}

int main() {
  event_loop loop;
  auto l = tcp_listener::bind("127.0.0.1", 0);
  auto port = l.port();
  std::string seen_body;
  server srv([&](request q) -> task<response> {
    if (q.target == "/throw") throw std::runtime_error("handler failed");
    seen_body = q.body;
    co_return response{200, "OK", {}, "ok"};
  });
  spawn(srv.serve(l));

  auto post = [](std::string target, std::string body) {
    return std::format("POST {} HTTP/1.1\r\nHost: x\r\nContent-Length: {}\r\n\r\n{}", target, body.size(), body);
  };

  expect(loop.run(raw(port, post("/hook", "{}"))) == 200, "handles_post: status");
  expect(seen_body == "{}", "handles_post: body");

  expect(loop.run(raw(port, "NOT HTTP\r\n\r\n")) == 400, "server_rejects_garbage_and_oversized: garbage -> 400");
  expect(loop.run(raw(port, "POST /hook HTTP/1.1\r\nHost: x\r\nContent-Length: 2000000\r\n\r\n")) == 413,
         "server_rejects_garbage_and_oversized: oversized -> 413");
  expect(loop.run(raw(port, post("/hook", "after"))) == 200, "server_rejects_garbage_and_oversized: still serving");

  expect(loop.run(raw(port, post("/throw", ""))) == 500, "handler_throws_500");
  expect(loop.run(raw(port, post("/hook", "x"))) == 200, "handler_throws_500: next ok");
  return finish();
}
