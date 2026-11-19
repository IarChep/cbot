import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.testing;

using namespace cbot;
using namespace cbot::net;
using namespace std::chrono_literals;

task<void> echo_once(tcp_listener& l) {
  auto s = co_await l.accept();
  std::array<char, 64> buf;
  auto n = co_await s.read(buf);
  co_await s.write_all(std::string_view(buf.data(), n));
}

task<std::string> echo_roundtrip(tcp_listener& l) {
  spawn(echo_once(l));
  auto c = co_await tcp_socket::connect("127.0.0.1", l.port());
  co_await c.write_all(std::string_view("ping"));
  std::array<char, 64> buf;
  auto n = co_await c.read(buf);
  co_return std::string(buf.data(), n);
}

task<void> accept_and_close(tcp_listener& l) {
  auto s = co_await l.accept();
  s.close();
}

task<std::size_t> eof_returns_zero(tcp_listener& l) {
  spawn(accept_and_close(l));
  auto c = co_await tcp_socket::connect("127.0.0.1", l.port());
  std::array<char, 16> buf;
  co_return co_await c.read(buf);
}

task<void> accept_and_hold(tcp_listener& l, std::optional<tcp_socket>& keep) {
  keep.emplace(co_await l.accept());
}

task<void> read_timeout(tcp_listener& l, std::optional<tcp_socket>& keep) {
  spawn(accept_and_hold(l, keep));
  auto c = co_await tcp_socket::connect("127.0.0.1", l.port());
  c.set_timeout(50ms);
  std::array<char, 16> buf;
  co_await c.read(buf);
}

int main() {
  event_loop loop;
  auto l = tcp_listener::bind("127.0.0.1", 0);
  expect(l.port() != 0, "listener got a port");

  expect(loop.run(echo_roundtrip(l)) == "ping", "echo_roundtrip");
  expect(loop.run(eof_returns_zero(l)) == 0, "eof_returns_zero");

  {
    std::optional<tcp_socket> keep;
    auto t0 = clock::now();
    try {
      loop.run(read_timeout(l, keep));
      expect(false, "read_timeout: no exception");
    } catch (const cbot::net_error& e) {
      expect(e.code == std::errc::timed_out, "read_timeout: code is timed_out");
      expect(clock::now() - t0 < 1s, "read_timeout: fired quickly");
    }
  }

  {
    auto closed = tcp_listener::bind("127.0.0.1", 0);
    auto port = closed.port();
    closed = tcp_listener{};  // close it so nothing listens on `port`
    expect_throws<cbot::net_error>([&] { loop.run(tcp_socket::connect("127.0.0.1", port)); },
                                   "connect_refused");
  }

  {
    auto eps = loop.run(resolve("localhost", 80));
    expect(!eps.empty(), "resolve_localhost");
  }
  return finish();
}
