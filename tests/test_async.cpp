import std;
import cbot.error;
import cbot.net;
import cbot.testing;

using namespace cbot::net;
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
  expect(loop.run(nested(100000)) == 100000, "deep_recursion");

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

  return finish();
}
