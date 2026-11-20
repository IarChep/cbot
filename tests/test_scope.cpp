// Structured scopes, cancellation and loop teardown (spec phase 4, parts A.2 and H.2).
import std;
import cbot.core;
import cbot.net.socket;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

task<void> sleep_then(std::chrono::milliseconds d, int& counter) {
  co_await sleep(d);
  ++counter;
}

task<void> sleep_catching(std::chrono::milliseconds d, bool& cancelled_seen) {
  try {
    co_await sleep(d);
  } catch (const cancelled&) {
    cancelled_seen = true;
    throw;
  }
}

task<void> fail_after(std::chrono::milliseconds d, std::string what) {
  co_await sleep(d);
  throw std::runtime_error(what);
}

task<void> wait_event_catching(event& e, bool& cancelled_seen) {
  try {
    co_await e.wait();
  } catch (const cancelled&) {
    cancelled_seen = true;
  }
}

task<void> lock_catching(async_mutex& m, bool& cancelled_seen) {
  try {
    co_await m.lock();
    m.unlock();
  } catch (const cancelled&) {
    cancelled_seen = true;
  }
}

task<void> read_catching(net::tcp_socket& s, bool& cancelled_seen) {
  std::array<char, 16> buf{};
  try {
    co_await s.read(buf);
  } catch (const cancelled&) {
    cancelled_seen = true;
  }
}

task<int> value_after(std::chrono::milliseconds d, int v) {
  co_await sleep(d);
  co_return v;
}

task<int> value_after_catching(std::chrono::milliseconds d, int v, bool& cancelled_seen) {
  try {
    co_await sleep(d);
  } catch (const cancelled&) {
    cancelled_seen = true;
    throw;
  }
  co_return v;
}

task<int> fail_int_after(std::chrono::milliseconds d) {
  co_await sleep(d);
  throw std::runtime_error("first");
}

template <class F>
bool within(std::chrono::milliseconds limit, F f) {
  auto t0 = std::chrono::steady_clock::now();
  f();
  return std::chrono::steady_clock::now() - t0 < limit;
}

// Reads its own frame from a pool job (as sql_store::run does with its parameters).
task<void> offload_reading_frame(std::atomic<bool>& done) {
  std::string local(64, 'x');
  co_await run_blocking([&] {
    std::this_thread::sleep_for(100ms);
    if (local.size() == 64) done = true;
  });
}

}  // namespace

int main() {
  {  // scope_waits_children
    event_loop loop;
    int done = 0;
    loop.run(scope::run([&](scope& s) -> task<> {
      s.spawn(sleep_then(10ms, done));
      s.spawn(sleep_then(10ms, done));
      co_return;
    }));
    expect(done == 2, "scope_waits_children");
  }
  {  // first_error_cancels_siblings
    event_loop loop;
    bool sibling_cancelled = false;
    bool fast = within(1s, [&] {
      expect_throws<std::runtime_error>(
          [&] {
            loop.run(scope::run([&](scope& s) -> task<> {
              s.spawn(fail_after(1ms, "a"));
              s.spawn(sleep_catching(1h, sibling_cancelled));
              co_return;
            }));
          },
          "first_error_cancels_siblings: error propagates");
    });
    expect(sibling_cancelled, "first_error_cancels_siblings: sibling got cancelled");
    expect(fast, "first_error_cancels_siblings: no waiting for the hour");
  }
  {  // cancelled_sleep_throws
    event_loop loop;
    bool seen = false;
    loop.run([&]() -> task<> {
      scope s;
      s.spawn(sleep_catching(1h, seen));
      co_await sleep(1ms);
      s.request_stop();
      try {
        co_await s.join();
      } catch (const cancelled&) {
      }
    }());
    expect(seen, "cancelled_sleep_throws");
  }
  {  // event_wait_cancelled, mutex_lock_cancelled
    event_loop loop;
    bool ev_seen = false, mx_seen = false;
    loop.run([&]() -> task<> {
      event e;
      async_mutex m;
      co_await m.lock();  // held, so the next lock waits
      scope s(scope::errors::log);
      s.spawn(wait_event_catching(e, ev_seen));
      s.spawn(lock_catching(m, mx_seen));
      co_await sleep(1ms);
      s.request_stop();
      co_await s.join();
      m.unlock();
    }());
    expect(ev_seen, "event_wait_cancelled");
    expect(mx_seen, "mutex_lock_cancelled");
  }
  {  // socket_read_cancelled
    event_loop loop;
    bool seen = false;
    loop.run([&]() -> task<> {
      auto listener = net::tcp_listener::bind("127.0.0.1", 0);
      auto client = co_await net::tcp_socket::connect("127.0.0.1", listener.port());
      auto server = co_await listener.accept();
      scope s(scope::errors::log);
      s.spawn(read_catching(server, seen));  // nothing is ever written
      co_await sleep(1ms);
      s.request_stop();
      co_await s.join();
    }());
    expect(seen, "socket_read_cancelled");
  }
  {  // cancelled_timers_do_not_accumulate (plan journal D2)
    event_loop loop;
    loop.run([&]() -> task<> {
      event e;
      for (int i = 0; i < 100'000; ++i) {
        e.reset();
        spawn([&]() -> task<> {  // runs on the next turn, after wait() below has suspended
          e.set();
          co_return;
        });
        co_await e.wait(30s);  // woken at once; its 30 s timer must go away
      }
    }());
    expect(loop.pending_timers() <= 16, std::format("cancelled timers released (pending {})", loop.pending_timers()));
    expect(within(100ms, [&] { loop.run(sleep(1ms)); }), "no stall from dead timers");
  }
  {  // loop_teardown_frees_frames
    long before = live_frames();
    {
      event_loop loop;
      spawn(sleep(1h));
      spawn([]() -> task<> {
        event never;
        co_await never.wait();
      });
      loop.run(sleep(1ms));
    }
    if (before >= 0) expect(live_frames() == before, std::format("loop_teardown_frees_frames ({} left)", live_frames() - before));
  }
  {  // when_any: the first to finish wins, the other is cancelled and awaited
    event_loop loop;
    bool loser_cancelled = false;
    bool fast = within(1s, [&] {
      auto r = loop.run(when_any(value_after(10ms, 1), value_after_catching(1h, 2, loser_cancelled)));
      expect(r.index() == 0 && std::get<0>(r) == 1, "when_any: first finisher's index and value");
    });
    expect(loser_cancelled, "when_any: loser cancelled");
    expect(fast, "when_any: no waiting for the loser's hour");
  }
  {  // when_any: a failure that finishes first is rethrown
    event_loop loop;
    bool other_cancelled = false;
    expect_throws<std::runtime_error>(
        [&] { loop.run(when_any(fail_int_after(1ms), value_after_catching(1h, 2, other_cancelled))); },
        "when_any: first failure rethrown");
    expect(other_cancelled, "when_any: rest cancelled after a failure");
  }
  {  // timeout
    event_loop loop;
    bool fast = within(1s, [&] { expect_throws<timeout_error>([&] { loop.run(timeout(10ms, sleep(1h))); }, "timeout: expires"); });
    expect(fast, "timeout: expires on time");
    expect(loop.run(timeout(1h, value_after(0ms, 5))) == 5, "timeout: value passes through");
  }
  {  // when_all: the first failure cancels the rest
    event_loop loop;
    bool second_cancelled = false;
    bool fast = within(1s, [&] {
      expect_throws<std::runtime_error>(
          [&] { loop.run(when_all(fail_int_after(1ms), value_after_catching(1h, 2, second_cancelled))); },
          "when_all: failure rethrown");
    });
    expect(second_cancelled && fast, "when_all: second cancelled, no waiting");
  }
  {  // offload_abandoned_at_teardown: the pool job outlives the frame that waited for it
    long before = live_frames();
    {
      event_loop loop;
      spawn([]() -> task<> { co_await offload([] { std::this_thread::sleep_for(100ms); return 1; }); });
      loop.run(sleep(1ms));
    }
    if (before >= 0) expect(live_frames() == before, "offload_abandoned_at_teardown: frames freed");
  }
  {  // offload_waits_for_job_on_frame_destruction: ~scope must not free a frame its pool job still reads
    std::atomic<bool> done{false};
    {
      event_loop loop;
      {
        scope s(scope::errors::log);
        s.spawn(offload_reading_frame(done));
        loop.run(sleep(20ms));
      }
      expect(done.load(), "offload_waits_for_job_on_frame_destruction: the job finished before ~scope returned");
    }
  }
  {  // loop_teardown_cancels_member_scopes: a scope that outlives its loop is drained by the loop
    bool seen = false;
    scope outer(scope::errors::log);
    {
      event_loop loop;
      outer.spawn(sleep_catching(1h, seen));
      loop.run(sleep(1ms));
    }
    expect(seen && outer.active() == 0, "loop_teardown_cancels_member_scopes: child cancelled before the loop went");
  }
  return finish();
}
