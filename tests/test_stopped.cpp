// Cancellation as a "stopped" signal (P2300 set_stopped, P3552 unhandled_stopped): a stopped
// coroutine is never resumed, the signal goes up to the nearest interception point, frames are
// destroyed (plan 2026-11-20-cbot-core-stopped-speed.md, task 1).
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

struct dtor_count {
  int& n;
  ~dtor_count() { ++n; }
};

task<void> forever() { co_await sleep(1h); }

task<int> five() { co_return 5; }

task<int> five_later() {
  co_await sleep(1h);
  co_return 5;
}

task<void> nothing() { co_return; }

// ---- stopped_is_not_resumed --------------------------------------------------------------------

task<void> sleeper(bool& after, bool& caught, int& dtors) {
  dtor_count d{dtors};
  try {
    co_await sleep(1h);
  } catch (...) {  // a stop is not an exception: this never runs
    caught = true;
    throw;
  }
  after = true;
}

void stopped_is_not_resumed() {
  long frames = live_frames();
  bool after = false, caught = false;
  int dtors = 0;
  {
    event_loop loop;
    scope s(scope::errors::log);
    s.spawn(sleeper(after, caught, dtors));
    loop.run(sleep(1ms));
    s.request_stop();
    loop.run(s.join());
    expect(!after && !caught && dtors == 1 && s.active() == 0,
           std::format("stopped_is_not_resumed: after={} caught={} dtors={}", after, caught, dtors));
  }
  if (frames >= 0) expect(live_frames() == frames, "stopped_is_not_resumed: no frame left");
}

// ---- stopped_as_optional_values ----------------------------------------------------------------

task<void> ready_values(std::optional<int>& v, bool& vd) {
  v = co_await stopped_as_optional(five());
  vd = co_await stopped_as_optional(nothing());
}

task<void> stopped_values(std::optional<int>& v, bool& vd, bool& reached) {
  v = co_await stopped_as_optional(five_later());  // stopped while it sleeps
  vd = co_await stopped_as_optional(forever());    // stop already requested: not even started
  reached = true;
}

void stopped_as_optional_values() {
  event_loop loop;
  std::optional<int> v;
  bool vd = false;
  loop.run(ready_values(v, vd));
  expect(v == 5 && vd, "stopped_as_optional_values: ready value 5, void true");

  std::optional<int> sv = -1;
  bool svd = true, reached = false;
  scope s(scope::errors::log);
  s.spawn(stopped_values(sv, svd, reached));
  loop.run(sleep(1ms));
  s.request_stop();
  loop.run(s.join());
  expect(!sv && !svd && reached, "stopped_as_optional_values: stopped value nullopt, void false");
}

// ---- stop_through_sixteen_levels ---------------------------------------------------------------

task<void> level(int d, event& ev, int& dtors) {
  dtor_count c{dtors};
  if (d == 0)
    co_await ev.wait();
  else
    co_await level(d - 1, ev, dtors);
}

void stop_through_sixteen_levels() {
  long frames = live_frames();
  int dtors = 0;
  {
    event_loop loop;
    event ev;
    scope s(scope::errors::log);
    s.spawn(level(15, ev, dtors));
    loop.run(sleep(1ms));
    s.request_stop();
    loop.run(s.join());
    expect(dtors == 16 && s.active() == 0, std::format("stop_through_sixteen_levels: {} of 16 frames destroyed", dtors));
    ev.set();  // nobody waits any more
  }
  if (frames >= 0) expect(live_frames() == frames, "stop_through_sixteen_levels: no frame left");
}

// ---- run_boundary_throws_cancelled -------------------------------------------------------------

task<int> self_stopping() {
  co_await just_stopped();
  co_return 1;
}

void run_boundary_throws_cancelled() {
  event_loop loop;
  expect_throws<cancelled>([&] { loop.run(self_stopping()); }, "run_boundary_throws_cancelled");
}

// ---- join_of_cancelled_joiner_is_stopped -------------------------------------------------------

task<void> observe(task<void> t, std::optional<bool>& out) { out = co_await stopped_as_optional(std::move(t)); }

task<void> joiner(bool& after, int& dtors) {
  scope inner(scope::errors::log);
  inner.spawn([](int& n) -> task<void> {
    dtor_count c{n};
    co_await sleep(1h);
  }(dtors));
  co_await inner.join();
  after = true;
}

void join_of_cancelled_joiner_is_stopped() {
  event_loop loop;
  bool after = false;
  int dtors = 0;
  std::optional<bool> out;
  scope s(scope::errors::log);
  s.spawn(observe(joiner(after, dtors), out));
  loop.run(sleep(1ms));
  s.request_stop();
  loop.run(s.join());
  expect(out == false && !after && dtors == 1,
         std::format("join_of_cancelled_joiner_is_stopped: out={} after={} child destroyed={}",
                     out ? (*out ? "true" : "false") : "none", after, dtors));
}

// ---- when_all_child_stopped_stops_all ----------------------------------------------------------

task<int> stops_after(std::chrono::milliseconds d) {
  co_await sleep(d);
  co_await just_stopped();
  co_return 0;
}

task<void> all_of(std::optional<std::tuple<int, int>>& out, bool& done) {
  out = co_await stopped_as_optional(when_all(stops_after(1ms), five_later()));
  done = true;
}

void when_all_child_stopped_stops_all() {
  event_loop loop;
  loop.use_manual_time();
  std::optional<std::tuple<int, int>> out = std::tuple{-1, -1};
  bool done = false;
  scope s(scope::errors::log);
  s.spawn(all_of(out, done));
  loop.advance(0ms);
  loop.advance(1ms);
  expect(done && !out && s.active() == 0, "when_all_child_stopped_stops_all: when_all stopped, sibling stopped");
}

// ---- on_shard_remote_stopped -------------------------------------------------------------------

std::optional<bool> g_remote;

task<void> remote_body(std::size_t i) {
  if (i != 0) co_return;
  spawn([]() -> task<void> {
    co_await sleep(10ms);
    shards::current()->stop();
  });
  g_remote = co_await stopped_as_optional(on_shard(1, []() -> task<void> { co_await sleep(1h); }));
}

void on_shard_remote_stopped() {
  shards s({.threads = 2});
  auto t0 = std::chrono::steady_clock::now();
  s.run<void>([](std::size_t i) { return remote_body(i); });
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  expect(g_remote == false && ms < 2000, std::format("on_shard_remote_stopped: caller stopped, run ended ({} ms)", ms));
}

// ---- scope_run_joins_before_stopped ------------------------------------------------------------

bool g_child_done = false;
bool g_done_when_stopped = false;
long g_ticker_ms = -1;

task<void> offload_then_flag() {
  co_await offload([] { std::this_thread::sleep_for(50ms); });
  g_child_done = true;
}

task<void> scope_run_case(std::optional<bool>& out) {
  out = co_await stopped_as_optional(scope::run([](scope& s) -> task<void> {
    s.spawn(offload_then_flag());
    co_await sleep(1h);
  }));
  g_done_when_stopped = g_child_done;
}

task<void> ticker() {
  auto t0 = std::chrono::steady_clock::now();
  co_await sleep(5ms);
  g_ticker_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}

void scope_run_joins_before_stopped() {
  event_loop loop;
  std::optional<bool> out;
  scope s(scope::errors::log), t(scope::errors::log);
  s.spawn(scope_run_case(out));
  loop.run(sleep(2ms));  // the child is in its offload now
  t.spawn(ticker());
  s.request_stop();
  loop.run(s.join());
  loop.run(t.join());
  expect(out == false && g_done_when_stopped,
         std::format("scope_run_joins_before_stopped: stopped after the child finished (child done: {})", g_done_when_stopped));
  expect(g_ticker_ms >= 0 && g_ticker_ms < 40,
         std::format("scope_run_joins_before_stopped: the loop was not blocked (5 ms sleep took {} ms)", g_ticker_ms));
}

// ---- stopped_parent_does_not_start_child -------------------------------------------------------

task<void> mark(bool& ran) {
  ran = true;
  co_return;
}

task<void> stop_then_child(scope& s, bool& ran) {
  s.request_stop();
  co_await mark(ran);
}

void stopped_parent_does_not_start_child() {
  event_loop loop;
  bool ran = false;
  scope s(scope::errors::log);
  s.spawn(stop_then_child(s, ran));
  loop.run(s.join());
  expect(!ran && s.active() == 0, "stopped_parent_does_not_start_child: the child never ran");
}

}  // namespace

int main() {
  stopped_is_not_resumed();
  stopped_as_optional_values();
  stop_through_sixteen_levels();
  run_boundary_throws_cancelled();
  join_of_cancelled_joiner_is_stopped();
  when_all_child_stopped_stops_all();
  on_shard_remote_stopped();
  scope_run_joins_before_stopped();
  stopped_parent_does_not_start_child();
  return finish();
}
