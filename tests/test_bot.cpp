import std;
import cbot.core;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.net.socket;
import cbot.modules;
import cbot.testing.bot;
import cbot.testing.harness;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

struct remind {
  [[=cbot::shard_key{}]] std::int64_t chat = 0;
};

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

// ---- the modules each block of main() runs on ----
struct seen {
  std::int64_t chat;
  int i;
  std::thread::id thread;
};
namespace m1 {
shared<std::vector<std::string>> g_order;  // handlers of different chats may run on different threads
shared<std::vector<seen>> g_log;
struct [[=cbot::module("basic")]] basic {
  [[=cbot::on::command("ping")]] std::string ping(context&) { return "pong"; }
  [[=cbot::on::command("n")]] void n(context& c, int i) {
    g_log.with([&](auto& l) { l.push_back({c.chat_id(), i, std::this_thread::get_id()}); });
  }
  [[=cbot::on::text]] task<> text(context& c);
};
task<> basic::text(context& c) {
  if (c.text() == "first") co_await cbot::sleep(20ms);
  g_order.with([&](auto& o) { o.push_back(std::string(c.text())); });
}
}  // namespace m1
namespace m2 {
std::atomic<int> g_handled{0};
struct [[=cbot::module("count")]] count {
  [[=cbot::on::text]] void text(context&) { g_handled.fetch_add(1); }
};
}  // namespace m2
namespace m3 {
std::atomic<bool> g_dialog{false}, g_sleep{false}, g_read{false}, g_reading{false};
struct [[=cbot::module("parked")]] parked {
  [[=cbot::on::command("ask")]] task<> ask(context& c);
  [[=cbot::on::command("nap")]] task<> nap(context&);
  [[=cbot::on::command("read")]] task<> read(context&) { return wait_read(g_read, g_reading); }
};
task<> parked::ask(context& c) {
  try {
    co_await c.ask("?");
  } catch (const dialog_cancelled&) {
    g_dialog = true;
    throw;
  }
}
task<> parked::nap(context&) {
  if (!co_await stopped_as_optional(cbot::sleep(1h))) {
    g_sleep = true;
    co_await just_stopped();
  }
}
}  // namespace m3
namespace m4 {
std::atomic<long> g_ran_on{-1};
struct [[=cbot::module("jobs")]] jobs {
  [[=cbot::on::job]] task<> fire(job_context& j, remind) {
    g_ran_on = long(j.shard());
    co_return;
  }
};
}  // namespace m4

int main() {
  {
  testing::harness<^^m1> t;
  auto& bot = t.bot();
  auto out = bot.text("/ping");
  expect(out.size() == 1 && out[0].method == "sendMessage" && out[0].json.contains(R"("text":"pong")"), "ping -> pong");

  auto& order = m1::g_order;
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
  auto& log = m1::g_log;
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
    testing::harness<^^m2> t;
    auto& bot = t.bot();
    auto& handled = m2::g_handled;
    std::string u = R"({"update_id":777,"message":{"message_id":1,"date":0,"chat":{"id":5,"type":"private"},)"
                    R"("from":{"id":5,"is_bot":false,"first_name":"U"},"text":"hi"}})";
    bot.feed_json(u);
    bot.feed_json(u);
    expect(handled == 1, std::format("a repeated update_id is handled once ({} times)", handled.load()));
    expect(bot.dropped_updates() == 1, std::format("the repeat is counted ({})", bot.dropped_updates()));
  }
  {  // shutdown: handlers waiting in ask(), sleep and a socket read are all cancelled, no frame left
    long before = live_frames();
    auto& dialog_seen = m3::g_dialog;
    auto& sleep_seen = m3::g_sleep;
    auto& read_seen = m3::g_read;
    auto& reading = m3::g_reading;
    {
      testing::harness<^^m3> t;
      auto& bot = t.bot();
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
    testing::harness<^^m4> t;
    auto& bot = t.bot();
    auto& ran_on = m4::g_ran_on;
    std::int64_t chat = 1;
    while (bot.threads() > 1 && shard_of(chat, bot.threads()) == 0) ++chat;  // a chat away from shard 0
    bot.run(bot.env().jobs->after(std::chrono::seconds(0), remind{chat}));  // scheduled on shard 0
    for (int i = 0; i < 200 && ran_on < 0; ++i) bot.run(cbot::sleep(5ms));
    expect(ran_on == long(shard_of(chat, bot.threads())),
           std::format("persistent job for chat {} ran on shard {} (want {})", chat, ran_on.load(), shard_of(chat, bot.threads())));
  }
  return finish();
}
