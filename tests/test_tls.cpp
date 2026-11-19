import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.tls;
import cbot.testing;

using namespace cbot;
using namespace cbot::net;
using namespace cbot::tls;

task<std::string> https_get_head(std::string host) {
  auto sock = co_await tcp_socket::connect(host, 443);
  auto s = co_await tls_stream::connect(std::move(sock), host, tls_config{});
  co_await s.write_all(std::format("GET / HTTP/1.1\r\nHost: {}\r\nConnection: close\r\n\r\n", host));
  std::string got;
  std::array<char, 4096> buf;
  while (got.size() < 12) {
    auto n = co_await s.read(buf);
    if (n == 0) break;
    got.append(buf.data(), n);
  }
  co_return got;
}

int main() {
  event_loop loop;
  std::println(std::cerr, "engine={}", default_engine::name);

  auto head = loop.run(https_get_head("api.telegram.org"));
  expect(head.starts_with("HTTP/1.1 "), std::format("telegram_get: got '{}'", head.substr(0, 40)));

  expect_throws<cbot::tls_error>([&] { loop.run(https_get_head("expired.badssl.com")); }, "expired_cert");
  expect_throws<cbot::tls_error>([&] { loop.run(https_get_head("wrong.host.badssl.com")); }, "wrong_host");
  expect_throws<cbot::tls_error>([&] { loop.run(https_get_head("self-signed.badssl.com")); }, "self_signed");
  return finish();
}
