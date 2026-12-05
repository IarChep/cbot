// cbot::antiflood (plan 5a task 3): a built-in module added as a root; one bucket per user for the
// whole bot, in the flood_buckets service of the user's shard.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;

using namespace cbot;

namespace fl {
std::atomic<int> g_handled{0};
struct [[=cbot::module("talk")]] talk {
  [[=cbot::on::text]] void said(context&) { g_handled.fetch_add(1); }
};
}  // namespace fl

int main() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    {
      fl::g_handled = 0;
      testing::harness<^^fl, ^^cbot::antiflood> t({.threads = n, .modules_json = R"({"antiflood":{"rate":1,"burst":2}})"});
      for (int i = 0; i < 3; ++i) t.user(1).send("spam");
      t.user(2).send("hi");
      expect(fl::g_handled.load() == 3, std::format("N={}: burst 2 per user ({} handled of 4)", n, fl::g_handled.load()));
    }
    {
      fl::g_handled = 0;
      testing::harness<^^fl, ^^cbot::antiflood> t({.threads = n, .modules_json = R"({"antiflood":{"rate":0.001,"burst":2}})"});
      for (std::int64_t chat = -1; chat >= -8; --chat) t.bot().push_text("spam", chat, 7);  // groups: chat != user
      t.bot().settle();
      expect(fl::g_handled.load() == 2, std::format("N={}: one user in 8 chats gets one burst ({} handled)", n, fl::g_handled.load()));
    }
    {
      testing::harness<^^fl, ^^cbot::antiflood> t({.threads = n, .modules_json = R"({"antiflood":{"rate":1000,"burst":1}})"});
      for (int user = 1; user <= 300; ++user) t.bot().push_text("x", user, user);
      t.bot().settle();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));  // every bucket refills in 1 ms
      std::set<std::size_t> swept;  // a bucket is forgotten at the next take on its shard: one user per shard
      for (std::int64_t u = 1000; swept.size() < n; ++u)
        if (swept.insert(shard_of(u, n)).second) t.user(u).send("x");
      std::atomic<std::size_t> tracked{0};
      t.bot().on_each_shard([&](std::size_t, services&) -> task<void> {
        tracked.fetch_add(cbot::service<flood_buckets>().tracked());
        co_return;
      });
      expect(tracked.load() <= n, std::format("N={}: refilled buckets are forgotten ({} tracked)", n, tracked.load()));
    }
  }
  return finish();
}
