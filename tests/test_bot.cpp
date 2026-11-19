import std;
import cbot.core;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.bot.antiflood;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

int main() {
  {
  testing::fake_bot bot;
  bot.routes().command("ping", [](context&) { return "pong"; });
  auto out = bot.text("/ping");
  expect(out.size() == 1 && out[0].method == "sendMessage" && out[0].json.contains(R"("text":"pong")"), "ping -> pong");

  shared<std::vector<std::string>> order;  // handlers of different chats may run on different threads
  bot.routes().on_text([&](context& c) -> task<> {
    if (c.text() == "first") co_await cbot::sleep(20ms);
    order.with([&](auto& o) { o.push_back(std::string(c.text())); });
  });
  bot.push_text("first");
  bot.push_text("second");
  bot.push_text("other chat", 2, 2);
  bot.settle();
  auto o = order.get();
  expect(o.size() == 3 && o[0] == "other chat" && o[1] == "first" && o[2] == "second",
         "one chat in order, other chats in parallel");

  out = bot.press("x");
  expect(out.size() == 1 && out[0].method == "answerCallbackQuery", "unhandled button is still answered");
  expect(bot.in_flight() == 0, "idle after completion");

  // 100 chats x 20 numbered messages, interleaved: each chat sees its numbers in order, on one thread
  struct seen {
    std::int64_t chat;
    int i;
    std::thread::id thread;
  };
  shared<std::vector<seen>> log;
  bot.routes().use(cbot::antiflood(1000.0, 1000));  // one middleware object, every shard uses it
  bot.routes().command("n", [&](context& c, int i) { log.with([&](auto& l) { l.push_back({c.chat_id(), i, std::this_thread::get_id()}); }); });
  for (int i = 0; i < 20; ++i)
    for (std::int64_t chat = 1; chat <= 100; ++chat) bot.push_text(std::format("/n {}", i), chat, chat);
  bot.settle();
  auto all = log.get();
  std::map<std::int64_t, std::vector<seen>> per_chat;
  for (auto& s : all) per_chat[s.chat].push_back(s);
  bool ordered = all.size() == 2000 && per_chat.size() == 100;
  std::set<std::thread::id> threads;
  for (auto& [chat, v] : per_chat)
    for (std::size_t k = 0; k < v.size(); ++k) {
      ordered = ordered && v[k].i == int(k) && v[k].thread == v[0].thread;
      threads.insert(v[k].thread);
    }
  expect(ordered, std::format("{} shard(s): every chat in order on one thread ({} updates)", bot.threads(), all.size()));
  expect(threads.size() == bot.threads(), std::format("{} thread(s) used of {}", threads.size(), bot.threads()));
  }
  {  // antiflood: one bucket per user for the whole bot, whichever shard the chat is on
    testing::fake_bot bot;
    std::atomic<int> handled{0};
    bot.routes().use(cbot::antiflood(0.001, 2));  // 2 at once, then nothing for a long while
    bot.routes().on_text([&](context&) { ++handled; });
    for (std::int64_t chat = -1; chat >= -8; --chat) bot.push_text("spam", chat, 7);  // groups: chat != user
    bot.settle();
    expect(handled == 2, std::format("antiflood: one user in 8 chats gets one burst ({} handled)", handled.load()));
  }
  return finish();
}
