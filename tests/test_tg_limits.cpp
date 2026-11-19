import std;
import cbot;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot;
using namespace std::chrono_literals;
using clk = cbot::clock;

constexpr std::string_view ok_msg = R"({"ok":true,"result":{"message_id":1,"date":1,"chat":{"id":5,"type":"private"}}})";

task<> three(tg::api& api, std::int64_t a, std::int64_t b, std::int64_t c) {
  co_await api.send_message({.chat_id = a, .text = "1"});
  co_await api.send_message({.chat_id = b, .text = "2"});
  co_await api.send_message({.chat_id = c, .text = "3"});
}

int main() {
  {  // global_rate: one limit for the whole process, from any number of threads
    tg::global_rate rate;
    auto t0 = clk::now();
    std::array<std::vector<clk::time_point>, 4> slots;
    {
      std::vector<std::jthread> senders;
      for (auto& s : slots)
        senders.emplace_back([&rate, &s, t0] {
          for (int k = 0; k < 100; ++k) s.push_back(rate.reserve(t0, 34ms));
        });
    }
    std::vector<clk::time_point> all;
    for (auto& s : slots) all.insert(all.end(), s.begin(), s.end());
    std::ranges::sort(all);
    bool spaced = std::ranges::adjacent_find(all, [](auto a, auto b) { return b - a < 34ms; }) == all.end();
    auto first_second = std::ranges::count_if(all, [&](auto t) { return t < t0 + 1s; });
    expect(all.size() == 400 && spaced, "global_rate: 400 sends from 4 threads, each 34 ms apart");
    expect(first_second <= 30, std::format("global_rate: {} in the first second (<= 30)", first_second));
  }
  cbot::event_loop loop;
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
  // the limiter forgets chats whose slot has passed
  {
    cbot::testing::fake_transport ft2;
    for (int i = 0; i < 1001; ++i) ft2.replies.emplace_back(ok_msg);
    tg::api api2("T", ft2.make());
    api2.limits = {.enabled = true, .global_interval = 0ms, .chat_interval = 1ms, .group_interval = 5ms};
    loop.run([&]() -> task<> {
      for (std::int64_t chat = 1; chat <= 1000; ++chat) {
        tg::send_message m;
        m.chat_id = chat;
        m.text = "x";
        co_await api2.send_message(std::move(m));
      }
    }());
    loop.run(cbot::sleep(20ms));
    loop.run(api2.send_message({.chat_id = 5000, .text = "x"}));
    expect(api2.tracked_chats() <= 1, std::format("limiter table shrinks ({} chats)", api2.tracked_chats()));
  }
  return finish();
}
