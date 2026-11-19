import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.http.message;
import cbot.http.client;
import cbot.testing;

using namespace cbot;
using namespace cbot::net;
using namespace cbot::http;
using namespace std::chrono_literals;

enum class mode { keep_alive, close_after_first, chunked, slow, echo_size, drop_posts };

struct server_state {
  mode m = mode::keep_alive;
  int accepts = 0;
  int active = 0;
  int max_active = 0;
  int posts = 0;
};

task<void> handle(tcp_socket s, server_state& st) {
  ++st.active;
  st.max_active = std::max(st.max_active, st.active);
  std::string buf;
  std::array<char, 65536> tmp;
  bool first = true;
  for (;;) {
    request req;
    std::expected<std::size_t, parse_error> r;
    while (!(r = parse_request(buf, req, 1 << 24)) && r.error() == parse_error::incomplete) {
      auto n = co_await s.read(tmp);
      if (n == 0) {
        --st.active;
        co_return;
      }
      buf.append(tmp.data(), n);
    }
    buf.erase(0, *r);
    if (req.method == "POST") ++st.posts;
    if (st.m == mode::drop_posts && req.method == "POST") {
      s.close();  // "processed" the POST, then the connection died before any response byte
      --st.active;
      co_return;
    }
    std::string out;
    switch (st.m) {
      case mode::chunked:
        out = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n";
        break;
      case mode::slow:
        co_await sleep(50ms);
        out = serialize(response{200, "OK", {}, "slow"});
        break;
      case mode::echo_size:
        out = serialize(response{200, "OK", {}, std::format("{} {}", req.hdrs["content-length"], req.body.size())});
        break;
      default:
        out = serialize(response{200, "OK", {}, "hello"});
    }
    co_await s.write_all(out);
    if (st.m == mode::close_after_first && first) {
      s.close();  // no "Connection: close": the client only finds out on reuse
      --st.active;
      co_return;
    }
    first = false;
  }
}

task<void> serve(tcp_listener& l, server_state& st) {
  for (;;) {
    auto s = co_await l.accept();
    ++st.accepts;
    spawn(handle(std::move(s), st));
  }
}

task<std::vector<response>> two_requests(client& c, origin o) {
  std::vector<response> out;
  out.push_back(co_await c.send(o, request{"GET", "/a", {}, ""}));
  co_await sleep(20ms);  // let the server close if it wants to
  out.push_back(co_await c.send(o, request{"GET", "/b", {}, ""}));
  co_return out;
}

task<std::vector<response>> get_then_post(client& c, origin o) {
  std::vector<response> out;
  out.push_back(co_await c.send(o, request{"GET", "/a", {}, ""}));
  co_await sleep(20ms);
  out.push_back(co_await c.send(o, request{"POST", "/sendMessage", {}, "{}"}));
  co_return out;
}

task<int> concurrent(client& c, origin o, int n) {
  int done = 0;
  for (int i = 0; i < n; ++i)
    spawn([](client& cl, origin org, int& count) -> task<void> {
      auto r = co_await cl.send(org, request{"GET", "/", {}, ""});
      if (r.body == "slow") ++count;
    }(c, o, done));
  while (done < n) co_await sleep(10ms);
  co_return done;
}

int main() {
  event_loop loop;
  auto l = tcp_listener::bind("127.0.0.1", 0);
  server_state st;
  spawn(serve(l, st));
  auto o = parse_origin(std::format("http://127.0.0.1:{}", l.port()));
  expect(!o.tls && o.host == "127.0.0.1" && o.port == l.port(), "parse_origin http");
  auto https = parse_origin("https://api.telegram.org");
  expect(https.tls && https.port == 443 && https.host == "api.telegram.org", "parse_origin https");

  {
    client c;
    st = {mode::keep_alive};
    auto rs = loop.run(two_requests(c, o));
    expect(rs[0].body == "hello" && rs[1].body == "hello", "keep_alive bodies");
    expect(st.accepts == 1, std::format("keep_alive_reuses: accepts={}", st.accepts));
  }
  {
    client c;
    st = {mode::close_after_first};
    auto rs = loop.run(two_requests(c, o));
    expect(rs[1].body == "hello", "client_retries_on_stale_connection: second request ok");
    expect(st.accepts == 2, std::format("client_retries_on_stale_connection: accepts={}", st.accepts));
  }
  {
    // the idle connection was closed by the server: a POST must go out on a fresh one, once
    client c;
    st = {mode::close_after_first};
    auto rs = loop.run(get_then_post(c, o));
    expect(rs[1].body == "hello", "stale_post_reconnects: POST succeeded");
    expect(st.accepts == 2 && st.posts == 1, std::format("stale_post_reconnects: accepts={} posts={}", st.accepts, st.posts));
  }
  {
    // the POST reached the server and then the connection died: never send it twice
    client c;
    st = {mode::drop_posts};
    expect_throws<cbot::net_error>([&] { loop.run(get_then_post(c, o)); }, "post_not_retried_after_send: fails");
    expect(st.posts == 1, std::format("post_not_retried_after_send: posts={}", st.posts));
  }
  {
    client c;
    st = {mode::chunked};
    auto r = loop.run(c.send(o, request{"GET", "/", {}, ""}));
    expect(r.body == "abc", "chunked_response");
  }
  {
    client c;
    st = {mode::echo_size};
    auto path = std::filesystem::temp_directory_path() / "cbot_client_upload.bin";
    {
      std::ofstream f(path, std::ios::binary);
      std::string data(200000, 'y');
      f.write(data.data(), std::streamsize(data.size()));
    }
    request q{"POST", "/up", {}, "", make_multipart({part{"document", "u.bin", "", path}})};
    auto expected_len = q.multipart->content_length();
    auto r = loop.run(c.send(o, std::move(q)));
    expect(r.body == std::format("{} {}", expected_len, expected_len), std::format("multipart_sent: {}", r.body));
    std::filesystem::remove(path);
  }
  {
    client c(cbot::tls::tls_config{}, 2);
    st = {mode::slow};
    expect(loop.run(concurrent(c, o, 5)) == 5, "limit_connections: all done");
    expect(st.max_active <= 2, std::format("limit_connections: max_active={}", st.max_active));
  }
  return finish();
}
