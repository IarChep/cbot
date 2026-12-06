// Persistent jobs handled by modules (plan 5a task 4): [[=cbot::on::job]], c.jobs().after, job_context,
// daily().
import std;
import cbot;
import cbot.testing;
import cbot.testing.bot;
import cbot.testing.harness;

using namespace cbot;
using namespace std::chrono_literals;

namespace jb {
struct reminder {
  [[=cbot::shard_key{}]] std::int64_t chat = 0;
  std::string text;
};
struct orphan {  // no on::job handler anywhere
  int x = 0;
};
std::atomic<int> g_fired{0};
std::atomic<long> g_shard{-1};
std::mutex g_mx;
std::string g_text;
struct [[=cbot::module("remind")]] remind {
  [[=cbot::on::command("remind")]] task<> set(context& c, int seconds, std::string text);
  [[=cbot::on::command("orphan")]] task<std::string> lost(context& c);
  [[=cbot::on::job]] task<> fire(job_context& j, reminder r);
};
task<> remind::set(context& c, int seconds, std::string text) {
  (void)co_await c.jobs().after(std::chrono::seconds(seconds), reminder{c.chat_id(), text});
  co_await c.reply("set");
}
task<std::string> remind::lost(context& c) {
  try {
    (void)co_await c.jobs().after(1s, orphan{});
  } catch (const cbot::error& e) {
    co_return std::string("refused: ") + e.what();
  }
  co_return "accepted";
}
task<> remind::fire(job_context& j, reminder r) {
  g_shard.store(long(j.shard()));
  {
    std::lock_guard l(g_mx);
    g_text = r.text;
  }
  g_fired.fetch_add(1);
  co_return;
}
}  // namespace jb

namespace jsvc {  // a service schedules jobs through its constructor's cbot::jobs_t& (spec C.2)
struct nudge {
  [[=cbot::shard_key{}]] std::int64_t chat = 0;
};
std::atomic<int> g_nudged{0};
struct [[=cbot::service("planner")]] planner {
  cbot::jobs_t& jobs;
  explicit planner(cbot::jobs_t& j) : jobs(j) {}
  task<std::string> plan(std::int64_t chat);
};
task<std::string> planner::plan(std::int64_t chat) { co_return co_await jobs.after(0s, nudge{chat}); }
struct [[=cbot::module("plans")]] plans {
  planner& p;
  explicit plans(planner& pp) : p(pp) {}
  [[=cbot::on::command("plan")]] task<std::string> plan(context& c);
  [[=cbot::on::job]] task<> fire(job_context&, nudge);
};
task<std::string> plans::plan(context& c) {
  auto id = co_await p.plan(c.chat_id());
  co_return "planned " + id;
}
task<> plans::fire(job_context&, nudge) {
  g_nudged.fetch_add(1);
  co_return;
}
}  // namespace jsvc

template <class P>
void wait_until(P done) {
  for (int i = 0; i < 400 && !done(); ++i) std::this_thread::sleep_for(5ms);
}

task<std::vector<std::size_t>> two_ticks(std::chrono::seconds tod) {
  auto g = daily(tod);
  std::vector<std::size_t> out;
  if (auto t = co_await g.next()) out.push_back(*t);
  co_return out;
}

int main() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    jb::g_fired = 0;
    jb::g_shard = -1;
    testing::harness<^^jb> t({.threads = n});
    std::int64_t chat = 5;
    while (n > 1 && shard_of(chat, n) == 0) ++chat;  // a chat away from shard 0
    t.user(chat).send("/remind 0 tea");
    wait_until([] { return jb::g_fired.load() > 0; });
    expect(jb::g_fired.load() == 1 && jb::g_shard.load() == long(shard_of(chat, n)) && jb::g_text == "tea",
           std::format("N={}: the module's on::job ran on the shard of the job's chat ({} on {})", n, jb::g_fired.load(), jb::g_shard.load()));
    t.user(chat).send("/orphan");
    expect(t.replied("refused: jobs: no handler for job type"), std::format("N={}: a job type without on::job is refused at after()", n));
  }
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    jsvc::g_nudged = 0;
    testing::harness<^^jsvc> t({.threads = n});
    t.user(7).send("/plan");
    for (int i = 0; i < 300 && jsvc::g_nudged.load() == 0; ++i) {
      if (n == 1) t.bot().run(cbot::sleep(10ms));  // one thread: drive its loop
      else std::this_thread::sleep_for(10ms);
    }
    expect(t.replied("planned ") && jsvc::g_nudged.load() == 1,
           std::format("N={}: a service schedules a job through its cbot::jobs_t& (nudged {})", n, jsvc::g_nudged.load()));
  }
  {  // stored: survives the bot being made again on the same file
    auto file = std::filesystem::temp_directory_path() / std::format("cbot-jobs-{}.db", std::random_device{}());
    auto url = "sqlite:" + file.string();
    jb::g_fired = 0;
    {
      testing::harness<^^jb> t({.threads = 1, .storage = url});
      t.user(9).send("/remind 1 later");
    }
    expect(jb::g_fired.load() == 0, "a job not due yet when the bot stops: not run");
    {
      testing::harness<^^jb> t({.threads = 1, .storage = url});
      t.bot().on_each_shard([](std::size_t i, services& s) -> task<void> {
        if (i == 0) co_await s.jobs->resume_stored();  // as cbot::bot does at start
      });
      for (int i = 0; i < 300 && jb::g_fired.load() == 0; ++i) t.bot().run(cbot::sleep(10ms));  // one thread: drive its loop
      expect(jb::g_fired.load() == 1 && jb::g_text == "later",
             std::format("a stored job runs after the bot is made again (fired {}, text '{}')", jb::g_fired.load(), jb::g_text));
    }
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
  }
  {  // daily(): a tick at the given UTC time of day
    auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    auto tod = (now - std::chrono::floor<std::chrono::days>(now)) + 1s;
    event_loop loop;
    auto t0 = std::chrono::steady_clock::now();
    auto ticks = loop.run(two_ticks(std::chrono::seconds(tod.count() % 86400)));
    auto took = std::chrono::steady_clock::now() - t0;
    expect(ticks == std::vector<std::size_t>{1} && took < 3s, "daily: the first tick at the next time of day");
  }
  return finish();
}
