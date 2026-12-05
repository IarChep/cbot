// from_callback, loop_handle and sleep_until (plan 4e task 1): a callback API, called on any thread,
// as an awaitable; a late or a missing callback never hangs the waiter or touches a destroyed loop.
import std;
import cbot.core;
import cbot.error;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

bool contains(std::string_view s, std::string_view part) { return s.find(part) != std::string_view::npos; }

task<void> value_from_a_thread() {
  auto before = std::this_thread::get_id();
  std::jthread worker;
  int v = co_await from_callback<int>([&worker](resume_fn<int> r) {
    worker = std::jthread([r] {
      std::this_thread::sleep_for(10ms);
      (void)r(42);
    });
  });
  expect(v == 42, "from_callback: the value a thread passes");
  expect(std::this_thread::get_id() == before, "from_callback: the waiter goes on on its own thread");
}

task<void> void_from_a_thread() {
  std::jthread worker;
  co_await from_callback<void>([&worker](resume_fn<void> r) {
    worker = std::jthread([r] {
      std::this_thread::sleep_for(5ms);
      (void)r();
    });
  });
  expect(true, "from_callback<void>: resumed");
}

task<void> called_at_once_and_twice() {
  bool first = false, second = true;
  int v = co_await from_callback<int>([&](resume_fn<int> r) {
    first = r(7);
    second = r(8);
  });
  expect(v == 7 && first && !second, "from_callback: called inside start (before the wait), a second call is refused");
}

task<void> failure() {
  std::string what;
  try {
    (void)co_await from_callback<int>([](resume_fn<int> r) { (void)r.fail(std::make_exception_ptr(std::runtime_error("x"))); });
  } catch (const std::runtime_error& e) {
    what = e.what();
  }
  expect(what == "x", "from_callback: fail() rethrows in the waiter");
}

task<void> dropped() {
  std::string what;
  try {
    (void)co_await from_callback<int>([](resume_fn<int>) {});
  } catch (const cbot::error& e) {
    what = e.what();
  }
  expect(contains(what, "dropped without being called"), "from_callback: every resume gone without a call is an error");
  what.clear();
  std::jthread worker;
  try {
    (void)co_await from_callback<int>([&worker](resume_fn<int> r) {
      worker = std::jthread([r]() mutable {
        std::this_thread::sleep_for(5ms);
        auto gone = std::move(r);  // the last copy dies on this thread, uncalled
      });
    });
  } catch (const cbot::error& e) {
    what = e.what();
  }
  expect(contains(what, "dropped without being called"), "from_callback: the last resume dropped on another thread");
}

task<void> late_after_a_stop() {
  std::atomic<int> late{-1};
  std::jthread worker;
  bool timed_out = false;
  try {
    (void)co_await timeout(10ms, from_callback<int>([&](resume_fn<int> r) {
      worker = std::jthread([r, &late] {
        std::this_thread::sleep_for(40ms);
        late.store(r(1) ? 1 : 0);
      });
    }));
  } catch (const timeout_error&) {
    timed_out = true;
  }
  co_await sleep(60ms);
  worker.join();
  expect(timed_out && late.load() == 0, "from_callback: a stopped waiter; the late value is refused (false)");
}

task<void> sleep_until_checks() {
  auto t0 = now();
  co_await sleep_until(t0 + 20ms);
  auto slept = now() - t0;
  auto t1 = now();
  co_await sleep_until(t1 - 1s);
  auto past = now() - t1;
  expect(slept >= 20ms && past < 5ms, "sleep_until: waits until the time, returns at once for a past one");
}

// The loop is destroyed while a resume is still held: calling it later is refused, no use after free.
void after_the_loop_is_gone() {
  std::optional<resume_fn<int>> kept;
  bool timed_out = false;
  std::thread([&] {
    event_loop loop;
    try {
      (void)loop.run(timeout(5ms, from_callback<int>([&kept](resume_fn<int> r) { kept = r; })));
    } catch (const timeout_error&) {
      timed_out = true;
    }
  }).join();
  bool delivered = true;
  std::thread([&] { delivered = (*kept)(1); }).join();
  kept.reset();
  expect(timed_out && !delivered, "from_callback: a resume called after its loop is gone returns false");
  loop_handle h;
  {
    event_loop loop;
    h = loop.handle();
    bool ran = false;
    expect(h.post([&ran] { ran = true; }), "loop_handle: post to a live loop");
    loop.run(sleep(1ms));
    expect(ran, "loop_handle: the posted job ran on the loop");
  }
  expect(!h.post([] {}), "loop_handle: post after the loop is gone returns false");
}

// N = 4: a callback from a foreign thread resumes the waiter on its shard's thread.
void on_a_shard() {
  std::atomic<int> ok{0};
  shards rt({.threads = 4});
  rt.run<void>([&](std::size_t i) -> task<void> {
    if (i != 2) co_return;
    auto mine = std::this_thread::get_id();
    std::jthread worker;
    int v = co_await from_callback<int>([&worker](resume_fn<int> r) {
      worker = std::jthread([r] {
        std::this_thread::sleep_for(5ms);
        (void)r(9);
      });
    });
    if (v == 9 && std::this_thread::get_id() == mine) ok.store(1);
  });
  expect(ok.load() == 1, "from_callback on shard 2: resumed on shard 2's thread");
}

}  // namespace

int main() {
  {
    event_loop loop;
    loop.run(value_from_a_thread());
    loop.run(void_from_a_thread());
    loop.run(called_at_once_and_twice());
    loop.run(failure());
    loop.run(dropped());
    loop.run(late_after_a_stop());
    loop.run(sleep_until_checks());
  }
  after_the_loop_is_gone();
  on_a_shard();
  return finish();
}
