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

}  // namespace

int main() {
  equal_deadlines_fire_in_order();
  return finish();
}
