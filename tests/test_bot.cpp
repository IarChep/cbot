import std;
import cbot.core;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.bot.antiflood;
import cbot.net.socket;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

struct remind {
  [[=cbot::shard_key{}]] std::int64_t chat = 0;
};
struct job_owner_t {};

task<void> read_nothing(net::tcp_socket& s, std::atomic<bool>& reading) {
  std::array<char, 8> buf{};
  reading = true;
  co_await s.read(buf);  // nothing is ever written
}

task<void> wait_read(std::atomic<bool>& cancelled_seen, std::atomic<bool>& reading) {
  auto listener = net::tcp_listener::bind("127.0.0.1", 0);
  auto client = co_await net::tcp_socket::connect("127.0.0.1", listener.port());
  auto server = co_await listener.accept();
  if (!co_await stopped_as_optional(read_nothing(server, reading))) {
    cancelled_seen = true;
    co_await just_stopped();
  }
}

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
  {  // Telegram repeats an update (webhook retry): it is handled once
    testing::fake_bot bot;
    std::atomic<int> handled{0};
    bot.routes().on_text([&](context&) { ++handled; });
    std::string u = R"({"update_id":777,"message":{"message_id":1,"date":0,"chat":{"id":5,"type":"private"},)"
                    R"("from":{"id":5,"is_bot":false,"first_name":"U"},"text":"hi"}})";
    bot.feed_json(u);
    bot.feed_json(u);
    expect(handled == 1, std::format("a repeated update_id is handled once ({} times)", handled.load()));
    expect(bot.dropped_updates() == 1, std::format("the repeat is counted ({})", bot.dropped_updates()));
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
  {  // shutdown: handlers waiting in ask(), sleep and a socket read are all cancelled, no frame left
    long before = live_frames();
    std::atomic<bool> dialog_seen{false}, sleep_seen{false}, read_seen{false}, reading{false};
    {
      testing::fake_bot bot;
      bot.routes().command("ask", [&](context& c) -> task<> {
        try {
          co_await c.ask("?");
        } catch (const dialog_cancelled&) {
          dialog_seen = true;
          throw;
        }
      });
      bot.routes().command("nap", [&](context&) -> task<> {
        if (!co_await stopped_as_optional(cbot::sleep(1h))) {
          sleep_seen = true;
          co_await just_stopped();
        }
      });
      bot.routes().command("read", [&](context&) { return wait_read(read_seen, reading); });
      bot.text("/ask", 1, 1);  // parks
      bot.push_text("/nap", 2, 2);
      bot.push_text("/read", 3, 3);
      for (int i = 0; i < 200 && !reading; ++i) bot.run(cbot::sleep(5ms));
    }
    expect(dialog_seen && sleep_seen && read_seen,
           std::format("shutdown cancels ask ({}), sleep ({}) and socket read ({})", dialog_seen.load(), sleep_seen.load(),
                       read_seen.load()));
    if (before >= 0) expect(live_frames() == before, std::format("shutdown leaves no frame ({})", live_frames() - before));
  }
  {  // a persistent job runs on the shard of its [[=cbot::shard_key]]
    testing::fake_bot bot;
    job_owner_t owner;
    std::atomic<long> ran_on{-1};
    bot.configure([&](services& s) {
      s.jobs->set_owner(owner);
      s.jobs->on<remind>([&ran_on](job_owner_t&, remind) -> task<> {
        ran_on = long(shard_id());
        co_return;
      });
    });
    std::int64_t chat = 1;
    while (bot.threads() > 1 && shard_of(chat, bot.threads()) == 0) ++chat;  // a chat away from shard 0
    bot.run(bot.env().jobs->after(std::chrono::seconds(0), remind{chat}));  // scheduled on shard 0
    for (int i = 0; i < 200 && ran_on < 0; ++i) bot.run(cbot::sleep(5ms));
    expect(ran_on == long(shard_of(chat, bot.threads())),
           std::format("persistent job for chat {} ran on shard {} (want {})", chat, ran_on.load(), shard_of(chat, bot.threads())));
  }
  return finish();
}
