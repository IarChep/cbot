// Manual (virtual) time for tests and the live coroutine frame counter.
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

task<int> one() { co_return 1; }

int main() {
  {  // virtual hour passes instantly
    event_loop loop;
    loop.use_manual_time();
    auto t0 = loop.now();
    bool done = false;
    spawn([&]() -> task<> {
      co_await sleep(1h);
      done = true;
    });
    auto wall = std::chrono::steady_clock::now();
    loop.advance(59min);
    expect(!done, "manual_time: not yet at 59 min");
    loop.advance(1min);
    expect(done, "manual_time: fired after a virtual hour");
    expect(loop.now() - t0 == 1h, "manual_time: now() moved by exactly 1 h");
    expect(std::chrono::steady_clock::now() - wall < 1s, "manual_time: no real waiting");
    expect(cbot::now() == loop.now(), "free now() follows the thread's loop");
  }
  {  // blocking work on the pool takes no virtual time: advance() waits for it before moving on
    event_loop loop;
    loop.use_manual_time();
    bool offloaded = false, seen = false;
    spawn([&]() -> task<> {
      co_await offload([] { std::this_thread::sleep_for(50ms); });  // a database statement, real time
      offloaded = true;
    });
    spawn([&]() -> task<> {
      co_await sleep(1s);  // a pool's busy timeout
      seen = offloaded;
    });
    loop.advance(10s);
    expect(offloaded && seen, "manual_time: a timer after an offload fires after the offload returned");
  }
  {  // frames are counted and freed
    long before = live_frames();
    if (before >= 0) {
      event_loop loop;
      expect(loop.run(one()) == 1, "frames: task ran");
      expect(live_frames() == before, "frames: frame freed after completion");
    } else {
      std::println("live_frames() disabled in this build (CBOT_COUNT_FRAMES off)");
    }
  }
  return finish();
}
