import std;
import cbot.prelude;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot::prelude;
using namespace std::chrono_literals;
using clk = cbot::net::clock;

constexpr std::string_view ok_msg = R"({"ok":true,"result":{"message_id":1,"date":1,"chat":{"id":5,"type":"private"}}})";

task<> three(tg::api& api, std::int64_t a, std::int64_t b, std::int64_t c) {
  co_await api.send_message({.chat_id = a, .text = "1"});
  co_await api.send_message({.chat_id = b, .text = "2"});
  co_await api.send_message({.chat_id = c, .text = "3"});
}

int main() {
  cbot::net::event_loop loop;
  cbot::testing::fake_transport ft;
  for (int i = 0; i < 30; ++i) ft.replies.emplace_back(ok_msg);
  tg::api api("T", ft.make());
  api.limits = {.enabled = true, .global_interval = 0ms, .chat_interval = 50ms, .group_interval = 120ms};

  auto t0 = clk::now();
  loop.run(three(api, 5, 5, 5));
  expect(clk::now() - t0 >= 100ms, "same chat: spaced by chat_interval");

  t0 = clk::now();
  loop.run(three(api, 11, 12, 13));
  expect(clk::now() - t0 < 45ms, "different chats: no waiting");

  t0 = clk::now();
  loop.run(three(api, -100, -100, 14));
  expect(clk::now() - t0 >= 120ms, "groups use the stricter group_interval");

  api.limits.global_interval = 40ms;
  t0 = clk::now();
  loop.run(three(api, 21, 22, 23));
  expect(clk::now() - t0 >= 80ms, "global interval applies across chats");

  api.limits.enabled = false;
  t0 = clk::now();
  loop.run(three(api, 5, 5, 5));
  expect(clk::now() - t0 < 45ms, "disabled limiter does not wait");

  api.limits = {.enabled = true, .global_interval = 0ms, .chat_interval = 500ms};
  ft.replies.clear();
  for (int i = 0; i < 2; ++i) ft.replies.emplace_back(R"({"ok":true,"result":{"id":1,"is_bot":true,"first_name":"b"}})");
  t0 = clk::now();
  loop.run([](tg::api& a) -> task<> {
    co_await a.get_me();
    co_await a.get_me();
  }(api));
  expect(clk::now() - t0 < 100ms, "non-sending methods are not limited");
  return finish();
}
