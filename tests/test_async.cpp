import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

task<int> forty_two() { co_return 42; }
task<int> add_one() { co_return co_await forty_two() + 1; }

task<void> throwing_task() {
  co_await sleep(1ms);
  throw cbot::net_error("boom", std::make_error_code(std::errc::connection_reset));
}

task<int> nested(int depth) {
  if (depth == 0) co_return 0;
  co_return co_await nested(depth - 1) + 1;
}

task<void> sleeper(std::chrono::milliseconds d, int id, std::vector<int>& out) {
  co_await sleep(d);
  out.push_back(id);
}

task<void> locker(async_mutex& m, std::vector<std::string>& log) {
  co_await m.lock();
  log.push_back("in");
  co_await sleep(10ms);
  log.push_back("out");
  m.unlock();
}

int main() {
  event_loop loop;

  // nested_values
  expect(loop.run(add_one()) == 43, "nested_values");

  // exception_propagates
  expect_throws<cbot::net_error>([&] { loop.run(throwing_task()); }, "exception_propagates");

  // deep_recursion: symmetric transfer keeps the stack flat
  // ASan/TSan disable the tail calls symmetric transfer relies on: their presets set CBOT_TEST_DEEP=2000
  const char* deep_env = std::getenv("CBOT_TEST_DEEP");
  const int deep = deep_env ? std::atoi(deep_env) : 100000;
  expect(loop.run(nested(deep)) == deep, "deep_recursion");

  // sleep_orders_wakeups
  {
    std::vector<int> order;
    spawn(sleeper(50ms, 1, order));
    spawn(sleeper(10ms, 2, order));
    loop.run(sleep(100ms));
    expect(order == std::vector<int>{2, 1}, "sleep_orders_wakeups");
  }

  // run_blocking_threads
  {
    auto loop_id = std::this_thread::get_id();
    auto body = [&]() -> task<void> {
      auto [pool_id, v] = co_await run_blocking([] { return std::pair{std::this_thread::get_id(), 7}; });
      expect(pool_id != loop_id, "run_blocking runs on pool thread");
      expect(std::this_thread::get_id() == loop_id, "run_blocking resumes on loop thread");
      expect(v == 7, "run_blocking result");
    };
    loop.run(body());
  }

  // run_blocking_throws
  {
    auto body = []() -> task<void> {
      co_await run_blocking([] { throw cbot::storage_error("db down"); });
    };
    expect_throws<cbot::storage_error>([&] { loop.run(body()); }, "run_blocking_throws");
  }

  // async_mutex_serializes
  {
    async_mutex m;
    std::vector<std::string> log;
    spawn(locker(m, log));
    spawn(locker(m, log));
    loop.run(sleep(60ms));
    expect(log == std::vector<std::string>{"in", "out", "in", "out"}, "async_mutex_serializes");
  }

  // post_from_thread: stop() from another thread ends run()
  {
    bool flag = false;
    std::jthread t([&] {
      std::this_thread::sleep_for(20ms);
      loop.post([&] {
        flag = true;
        loop.stop();
      });
    });
    loop.run(sleep(10s));
    expect(flag, "post_from_thread");
  }

  // interrupt(): async-signal/other-thread safe stop (Ctrl+C path)
  {
    auto t0 = clock::now();
    std::jthread t([&] {
      std::this_thread::sleep_for(20ms);
      loop.interrupt();
    });
    loop.run(sleep(10s));
    expect(clock::now() - t0 < 5s, "interrupt_from_thread");
  }

  // on_interrupt: the first interrupt runs the handler on the loop thread, the second stops
  {
    int calls = 0;
    auto loop_id = std::this_thread::get_id();
    bool on_loop_thread = false;
    loop.on_interrupt([&] {
      ++calls;
      on_loop_thread = std::this_thread::get_id() == loop_id;
    });
    auto t0 = clock::now();
    std::jthread t([&] {
      std::this_thread::sleep_for(20ms);
      loop.interrupt();
      std::this_thread::sleep_for(50ms);
      loop.interrupt();
    });
    loop.run(sleep(10s));
    expect(calls == 1 && on_loop_thread, "on_interrupt: handler once, on the loop thread");
    expect(clock::now() - t0 >= 60ms && clock::now() - t0 < 5s, "on_interrupt: second interrupt stops");
  }

  // event: set wakes every waiter; stays set until reset
  {
    event ev;
    int woken = 0;
    auto waiter = [&]() -> task<void> {
      co_await ev.wait();
      ++woken;
    };
    spawn(waiter);
    spawn(waiter);
    auto body = [&]() -> task<void> {
      co_await sleep(5ms);
      expect(woken == 0, "event: waiters block before set");
      expect(!co_await ev.wait(10ms), "event: wait(timeout) without set -> false");
      ev.set();
      co_await sleep(5ms);
      expect(woken == 2, "event: set wakes both waiters");
      expect(ev.is_set(), "event: stays set");
      expect(co_await ev.wait(1ms), "event: wait after set returns at once");
      ev.reset();
      expect(!co_await ev.wait(10ms), "event: reset -> waits again");
    };
    loop.run(body());
  }

  // spawn(callable): captures live until the coroutine finishes
  {
    std::string out;
    {
      std::string captured(100, 'x');
      spawn([captured, &out]() -> task<void> {
        co_await sleep(5ms);
        out = captured;
      });
    }
    loop.run(sleep(20ms));
    expect(out == std::string(100, 'x'), "spawn(callable) keeps captures alive");
  }

  // all: runs concurrently, returns a tuple, rethrows after every task finished
  {
    auto slow = [](int v) -> task<int> {
      co_await sleep(30ms);
      co_return v;
    };
    auto quiet = []() -> task<void> { co_await sleep(30ms); };
    auto t0 = clock::now();
    auto [a, b, c] = loop.run(all(slow(1), slow(2), quiet()));
    expect(clock::now() - t0 < 55ms, "all: concurrent");
    expect(a == 1 && b == 2 && std::is_same_v<decltype(c), std::monostate>, "all: tuple result");

    bool second_unwound = false;
    auto boom = []() -> task<int> {
      co_await sleep(1ms);
      throw std::runtime_error("boom");
    };
    auto late = [&]() -> task<void> {
      try {
        co_await sleep(20ms);
      } catch (const cancelled&) {
        second_unwound = true;
        throw;
      }
    };
    expect_throws<std::runtime_error>([&] { loop.run(all(boom(), late())); }, "all: rethrows");
    expect(second_unwound, "all: cancels the rest and waits for them before rethrowing");

    std::vector<task<int>> v;
    for (int i = 0; i < 3; ++i) v.push_back(slow(i));
    expect(loop.run(all(std::move(v))) == std::vector<int>{0, 1, 2}, "all(vector<task<T>>)");
    std::vector<task<void>> vv;
    vv.push_back(quiet());
    vv.push_back(quiet());
    loop.run(all(std::move(vv)));
  }

  // async_mutex::scoped: second coroutine enters only after the first guard is destroyed
  {
    async_mutex m;
    std::vector<std::string> log;
    auto worker = [&](bool fail) -> task<void> {
      try {
        auto guard = co_await m.scoped();
        log.push_back("in");
        co_await sleep(10ms);
        log.push_back("out");
        if (fail) throw std::runtime_error("x");
      } catch (const std::runtime_error&) {
      }
    };
    spawn([&]() -> task<void> { co_await worker(true); });
    spawn([&]() -> task<void> { co_await worker(false); });
    loop.run(sleep(60ms));
    expect(log == std::vector<std::string>{"in", "out", "in", "out"}, "scoped lock serializes, also on throw");
    expect(!m.locked(), "scoped lock released");
  }

  // log::exception(exception_ptr) never throws
  {
    auto logs = [](auto thrower) {
      try {
        thrower();
      } catch (...) {
        cbot::log::exception(std::current_exception());
      }
      return true;
    };
    expect(logs([] { throw std::runtime_error("rt"); }), "log::exception runtime_error");
    expect(logs([] { throw cbot::error("ce"); }), "log::exception cbot::error");
    expect(logs([] { throw 42; }), "log::exception int");
  }

  return finish();
}
