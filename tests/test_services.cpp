// Services (spec G.1, plan 4e): annotations, scan and compile-time rules (task 2), per-shard
// instances and their lifecycle (task 3), single services and remote<S> (task 4).
import std;
import cbot.testing;
import cbot;
import cbot.testing.bot;
import cbot.testing.harness;

using namespace cbot;

// ---- task 2: scan and rules ----
namespace far {  // outside the roots: pulled in because a module takes it
struct [[=cbot::service("archive")]] archive {};
}  // namespace far
namespace svc {
struct [[=cbot::service("clock")]] clock {
  cbot::task<> run();
};
struct [[=cbot::service("mailer")]] mailer {
  clock& c;
  explicit mailer(clock& cc) : c(cc) {}
};
struct [[=cbot::module("news")]] news {
  news(mailer&, far::archive&) {}
  [[=cbot::on::command("news")]] std::string go(context&) { return "news"; }
};
cbot::task<> clock::run() { co_return; }
}  // namespace svc

// Char by char: under UBSan, string_view's find/compare on a define_static_string pointer is not a
// constant expression (as in test_manager).
consteval bool has(std::string_view s, std::string_view part) {
  for (std::size_t i = 0; i + part.size() <= s.size(); ++i) {
    std::size_t j = 0;
    while (j < part.size() && s[i + j] == part[j]) ++j;
    if (j == part.size()) return true;
  }
  return false;
}
consteval bool same(std::string_view a, std::string_view b) { return a.size() == b.size() && has(a, b); }

consteval bool names_are(std::span<const std::meta::info> found, std::initializer_list<std::string_view> want) {
  if (found.size() != want.size()) return false;
  std::size_t i = 0;
  for (auto w : want)
    if (modules::service_name_of(found[i++]) != w) return false;
  return true;
}
static_assert(modules::services_error<^^svc>().empty(), modules::services_error<^^svc>());
static_assert(names_are(modules::scan_services<^^svc>(), {"archive", "clock", "mailer"}),
              "services: by name, dependencies first, one taken by a module pulled in from outside the roots");
static_assert(modules::service_error<svc::clock>().empty() && !modules::is_single_service(^^svc::clock));
static_assert(has(modules::service_error<svc::news>(), "is not a service"));

// ---- task 3: per-shard services, their lifecycle, cbot::service<S>(), "services" config ----
namespace life {
std::mutex g_mx;
std::vector<std::string> g_log;  // shard 0's events in order
std::atomic<int> g_cleaned{0}, g_started{0};
void note(std::string what) {
  if (shard_id() != 0) return;
  std::lock_guard l(g_mx);
  g_log.push_back(std::move(what));
}
struct [[=cbot::service("counter")]] counter_service {
  struct config {
    [[=cbot::range(1, 100)]] int step = 1;
  };
  const config& cfg;
  storage::database& db;
  int n = 0;
  counter_service(const config& c, storage::database& d) : cfg(c), db(d) { note("make service"); }
  task<> start();
  task<> run();
  task<> stop();
  int bump() { return n += cfg.step; }
};
struct [[=cbot::module("ctr")]] ctr {
  counter_service& svc;
  explicit ctr(counter_service& s) : svc(s) { note("make module"); }
  task<> start();
  task<> stop();
  [[=cbot::on::command("bump")]] std::string bump(context&) {
    return std::format("{} {}", svc.bump(), &svc == &cbot::service<counter_service>() ? "same" : "other");
  }
};
task<> write_mark(storage::database& db, std::string key) { co_await db.set(std::move(key), std::string("cleaned")); }
task<> counter_service::start() {
  note("start service");
  co_return;
}
task<> counter_service::run() {
  co_await db.set(std::format("run:{}", shard_id()), std::string("started"));  // the storage is open
  g_started.fetch_add(1);
  note("run started");
  if (!co_await stopped_as_optional(sleep(std::chrono::hours(1)))) {
    note("run cancelled");
    co_await detail::unstoppable(write_mark(db, std::format("run-stop:{}", shard_id())));  // still open
    g_cleaned.fetch_add(1);
    co_await just_stopped();
  }
}
task<> counter_service::stop() {
  note("stop service");
  co_return;
}
task<> ctr::start() {
  note("start module");
  co_return;
}
task<> ctr::stop() {
  note("stop module");
  co_return;
}
}  // namespace life

void lifecycle() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    life::g_log.clear();
    life::g_cleaned = 0;
    life::g_started = 0;
    {
      testing::harness<^^life> t({.threads = n, .services_json = R"({"counter":{"step":5}})"});
      expect(t.user(1).send("/bump").size() > 0 && t.replied("5 same"), std::format("N={}: the module's service is this shard's, config step 5", n));
      for (int i = 0; i < 50 && life::g_started.load() < int(n); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      expect(life::g_started.load() == int(n), std::format("N={}: run() started on every shard, after the storage opened", n));
    }
    expect(life::g_cleaned.load() == int(n), std::format("N={}: run() cancelled at stop, its cleanup wrote to the open storage", n));
    std::vector<std::string> want{"make service", "make module", "start service", "start module", "run started",
                                  "stop module",  "run cancelled", "stop service"};
    expect(life::g_log == want, std::format("N={}: services made and started before the modules, run() cancelled after the modules stop", n));
  }
  testing::fake_bot fb;
  auto set_error = [&](std::string json) {
    try {
      modules::shard_set<^^life> set(modules::shard_env{.api = &fb.env().api, .db = &fb.db(), .services_json = std::move(json)});
    } catch (const config_error& e) {
      return std::string(e.what());
    }
    return std::string();
  };
  auto e = set_error(R"({"counter":{"step":500}})");
  expect(e.contains("services.counter.step: 500 is out of range 1..100"), "a service's config is checked with its path: " + e);
  expect_throws<cbot::error>([] { (void)cbot::service<life::counter_service>(); }, "cbot::service<S>() off the shards: an error");
  static_assert(same(modules::found_report<^^life>(), "found 1 module(s): ctr; 1 service(s): counter; 0 entit(ies)"));
}

// ---- task 4: a single service and remote<S> ----
namespace one {
std::atomic<int> g_made{0}, g_off_shard0{0};
struct [[=cbot::service("visits"), =cbot::single]] visits {
  int n = 0;
  visits() { g_made.fetch_add(1); }
  int hit() {
    if (shard_id() != 0) g_off_shard0.fetch_add(1);
    return ++n;
  }
  task<int> total_later();
  std::size_t echo(std::string s) { return s.size(); }
  void reset() { n = 0; }
};
task<int> visits::total_later() {
  co_await yield();
  co_return n;
}
struct [[=cbot::module("vmod")]] vmod {
  remote<visits>& v;
  explicit vmod(remote<visits>& r) : v(r) {}
  [[=cbot::on::command("hit")]] task<std::string> hit(context&);
};
task<std::string> vmod::hit(context&) {
  int n = co_await v.call(&visits::hit);
  co_return std::format("hit {}", n);
}
task<void> hit_many(int times) {
  remote<visits> r;
  for (int i = 0; i < times; ++i) (void)co_await r.call(&visits::hit);
}
}  // namespace one

void single_service() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    one::g_made = 0;
    one::g_off_shard0 = 0;
    testing::harness<^^one> t({.threads = n});
    expect(one::g_made.load() == 1, std::format("N={}: a single service is made once, on shard 0", n));
    expect(t.user(7).send("/hit").size() > 0 && t.replied("hit 1"), std::format("N={}: a module calls it through remote<S>&", n));
    t.bot().on_each_shard([](std::size_t, services&) -> task<void> { return one::hit_many(250); });
    int total = -1, later = -1;
    std::size_t echoed = 0;
    t.bot().on_each_shard([&](std::size_t i, services&) -> task<void> {
      if (i == 0) {
        total = cbot::service<one::visits>().n;
        later = co_await remote<one::visits>{}.call(&one::visits::total_later);
        echoed = co_await remote<one::visits>{}.call(&one::visits::echo, std::string("abc"));
      }
    });
    expect(total == 1 + int(n) * 250 && later == total, std::format("N={}: {} concurrent calls from every shard, exact ({})", n, n * 250, total));
    expect(one::g_off_shard0.load() == 0, std::format("N={}: the single service's methods ran on shard 0 only", n));
    expect(echoed == 3, "remote<S>::call with a std::string argument and a task<R> method");
  }
  // no single service anywhere (a bot without it, or stopping): the caller gets cbot::error
  testing::fake_bot fb({.threads = 2});
  std::string what;
  fb.on_each_shard([&](std::size_t i, services&) -> task<void> {
    if (i != 1) co_return;
    try {
      (void)co_await remote<one::visits>{}.call(&one::visits::hit);
    } catch (const cbot::error& e) {
      what = e.what();
    }
  });
  expect(what.contains("is stopped"), "remote<S>::call when S is gone: cbot::error ('" + what + "')");
}

// ---- task 5: stopping as the bot does ----
namespace order5 {
std::atomic<int> g_ok{0}, g_err{0}, g_run_cancelled{0};
std::mutex g_mx;
std::optional<resume_fn<int>> g_resume;  // run() is waiting on it when the bot stops
struct [[=cbot::service("tally"), =cbot::single]] tally {
  int n = 0;
  int add() { return ++n; }
};
struct [[=cbot::service("waiter")]] waiter {
  task<> run();
};
task<> waiter::run() {
  if (shard_id() != 0) co_return;
  auto v = co_await stopped_as_optional(from_callback<int>([](resume_fn<int> r) {
    std::lock_guard l(g_mx);
    g_resume = r;
  }));
  if (!v) {
    g_run_cancelled.fetch_add(1);
    co_await just_stopped();
  }
}
struct [[=cbot::module("closer")]] closer {
  remote<tally>& t;
  explicit closer(remote<tally>& r) : t(r) {}
  task<> stop();
  [[=cbot::on::command("noop")]] std::string noop(context&) { return "ok"; }
};
task<> closer::stop() {
  try {
    (void)co_await t.call(&tally::add);
    g_ok.fetch_add(1);
  } catch (const cbot::error&) {
    g_err.fetch_add(1);
  }
}
}  // namespace order5

void stopping() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    order5::g_ok = 0;
    order5::g_err = 0;
    order5::g_run_cancelled = 0;
    {
      testing::harness<^^order5> t({.threads = n});
      expect(t.user(3).send("/noop").size() > 0, "the app runs");
      for (int i = 0; i < 100; ++i) {
        {
          std::lock_guard l(order5::g_mx);
          if (order5::g_resume) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    }
    expect(order5::g_ok.load() == int(n) && order5::g_err.load() == 0,
           std::format("N={}: every shard's module reaches the single service in its stop() (shard 0 stops last)", n));
    expect(order5::g_run_cancelled.load() == 1, std::format("N={}: run() waiting on a callback is cancelled at stop", n));
    bool late = true;
    {
      std::lock_guard l(order5::g_mx);
      late = order5::g_resume && (*order5::g_resume)(1);
      order5::g_resume.reset();
    }
    expect(!late, std::format("N={}: the callback after the stop is refused", n));
  }
}

int main() {
  expect(true, "task 2: the scan and the rules are static_asserts and compile_fail tests");
  stopping();
  lifecycle();
  single_service();
  return finish();
}
