// The core against what coroutine runtimes are held to (review 2026-11-20): ordering, scheduling
// and cancellation points, cancellation and destruction in every wait, lifetime rules.
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

task<void> record_after(std::chrono::milliseconds d, int id, std::vector<int>& out) {
  co_await sleep(d);
  out.push_back(id);
}

void equal_deadlines_fire_in_order() {
  event_loop loop;
  loop.use_manual_time();
  std::vector<int> order;
  scope s(scope::errors::log);
  for (int i = 0; i < 100; ++i) s.spawn(record_after(10ms, i, order));
  loop.advance(0ms);  // every sleeper armed its timer, all for the same instant
  loop.advance(10ms);
  std::vector<int> want(100);
  std::iota(want.begin(), want.end(), 0);
  expect(order == want, "equal_deadlines_fire_in_order: timers with one deadline fire as armed");
}

// ---- task 3: yield() and cancellation points on the ready path ----

task<void> stepper(char who, std::string& out) {
  for (int i = 0; i < 3; ++i) {
    out += who;
    out += char('0' + i);
    co_await yield();
  }
}

void yield_interleaves() {
  event_loop loop;
  std::string out;
  scope s(scope::errors::log);
  s.spawn(stepper('A', out));
  s.spawn(stepper('B', out));
  loop.run(s.join());
  expect(out == "A0B0A1B1A2B2", std::format("yield_interleaves: {}", out));
}

task<void> busy(async_mutex& m, long n, const bool& flag, long& seen_at) {
  for (long i = 0; i < n; ++i) {
    co_await m.lock();
    m.unlock();
    co_await yield();
    if (flag && seen_at < 0) seen_at = i;
  }
}

task<void> set_after(std::chrono::milliseconds d, bool& flag) {
  co_await sleep(d);
  flag = true;
}

void busy_loop_with_yield_lets_timers_run() {
  event_loop loop;
  async_mutex m;
  bool flag = false;
  long seen_at = -1;
  scope s(scope::errors::log);
  s.spawn(busy(m, 100'000, flag, seen_at));
  s.spawn(set_after(1ms, flag));
  loop.run(s.join());
  expect(seen_at >= 0 && seen_at < 100'000, std::format("busy_loop_with_yield_lets_timers_run: timer seen at step {}", seen_at));
}

// Each probe awaits something that is ready right away, in a scope whose stop was requested.
task<void> probe(task<void> op, int& cancelled_count) {
  try {
    co_await std::move(op);
  } catch (const cancelled&) {
    ++cancelled_count;
  }
}
task<void> lock_once(async_mutex& m) {
  co_await m.lock();
  m.unlock();
}
task<void> lock_for_once(async_mutex& m) {
  if (co_await m.lock_for(1s)) m.unlock();
}
task<void> scoped_once(async_mutex& m) { auto g = co_await m.scoped(); }
task<void> acquire_once(semaphore& s) {
  co_await s.acquire();
  s.release();
}
task<void> recv_once(channel<int>& ch) { (void)co_await ch.recv(); }
task<void> send_once(channel<int>& ch) { co_await ch.send(2); }
task<void> wait_once(event& ev) { co_await ev.wait(); }
task<void> wait_for_once(event& ev) { (void)co_await ev.wait(1s); }
task<void> sleep_zero() { co_await sleep(0ms); }
task<void> yield_once() { co_await yield(); }

void ready_awaits_are_cancellation_points() {
  event_loop loop;
  async_mutex m;
  semaphore sem(1);
  channel<int> full(4), roomy(4);
  loop.run(full.send(1));
  event ev;
  ev.set();
  int n = 0;
  scope s(scope::errors::log);
  s.request_stop();
  s.spawn(probe(lock_once(m), n));
  s.spawn(probe(lock_for_once(m), n));
  s.spawn(probe(scoped_once(m), n));
  s.spawn(probe(acquire_once(sem), n));
  s.spawn(probe(recv_once(full), n));
  s.spawn(probe(send_once(roomy), n));
  s.spawn(probe(wait_once(ev), n));
  s.spawn(probe(wait_for_once(ev), n));
  s.spawn(probe(sleep_zero(), n));
  s.spawn(probe(yield_once(), n));
  loop.run(s.join());
  expect(n == 10, std::format("ready_awaits_are_cancellation_points: {} of 10 ready waits threw cancelled", n));
  expect(!m.locked() && sem.available() == 1 && full.size() == 1 && roomy.size() == 0,
         "ready_awaits_are_cancellation_points: nothing taken by a cancelled wait");
}

}  // namespace

int main() {
  equal_deadlines_fire_in_order();
  yield_interleaves();
  busy_loop_with_yield_lets_timers_run();
  ready_awaits_are_cancellation_points();
  return finish();
}
