// Core primitive costs (no storage, no Telegram): what one operation of each costs, in ns.
//   bench_core [scale]   (default 1; every count is multiplied by it)
// Same shape as the micro-benchmarks of Seastar (perf tests of smp/future), Tokio (spawn, ping-pong,
// mpsc) and cppcoro (task chains): spawn into a scope, wake-ups, channel, timers, mutex, cross-shard.
import std;
import cbot.core;

using namespace cbot;

namespace {

using bench_clock = std::chrono::steady_clock;

void report(std::string_view what, long n, bench_clock::time_point t0) {
  auto dt = std::chrono::duration<double, std::nano>(bench_clock::now() - t0).count();
  std::println("{:<34} {:>10} ops  {:>9.1f} ns/op", what, n, dt / double(n));
}

task<void> noop() { co_return; }

// n children alive at once, then joined: insert, schedule, finish, erase
task<void> spawn_wide(long n) {
  scope s(scope::errors::log);
  for (long i = 0; i < n; ++i) s.spawn(noop());
  co_await s.join();
}

// n children in batches of 64: the live set stays small (a dispatcher's normal case)
task<void> spawn_batches(long n) {
  scope s(scope::errors::log);
  for (long i = 0; i < n; i += 64) {
    for (long k = 0; k < 64; ++k) s.spawn(noop());
    co_await s.join();
  }
}

task<void> ping(event& mine, event& theirs, long n) {
  for (long i = 0; i < n; ++i) {
    co_await mine.wait();
    mine.reset();
    theirs.set();
  }
}

task<void> ping_pong(long n) {
  event a, b;
  scope s(scope::errors::log);
  s.spawn(ping(a, b, n));
  s.spawn(ping(b, a, n));
  a.set();
  co_await s.join();
}

// the same hand-off through semaphore::acquire(), an awaiter: no coroutine frame per wait
task<void> sem_ping(semaphore& mine, semaphore& theirs, long n) {
  for (long i = 0; i < n; ++i) {
    co_await mine.acquire();
    theirs.release();
  }
}

task<void> sem_ping_pong(long n) {
  semaphore a(0), b(0);
  scope s(scope::errors::log);
  s.spawn(sem_ping(a, b, n));
  s.spawn(sem_ping(b, a, n));
  a.release();
  co_await s.join();
}

task<void> produce(channel<long>& ch, long n) {
  for (long i = 0; i < n; ++i) co_await ch.send(i);
  ch.close();
}

task<void> consume(channel<long>& ch, long& sum) {
  while (auto v = co_await ch.recv()) sum += *v;
}

task<void> channel_flow(long n) {
  channel<long> ch(64);
  long sum = 0;
  scope s(scope::errors::log);
  s.spawn(produce(ch, n));
  s.spawn(consume(ch, sum));
  co_await s.join();
  if (sum != n * (n - 1) / 2) throw std::runtime_error("channel: wrong sum");
}

task<void> sleeper() { co_await sleep(std::chrono::hours(1)); }

// n sleeping tasks (n timers in the heap), then all cancelled: add + cancel + unwind
task<void> timers(long n) {
  scope s(scope::errors::log);
  for (long i = 0; i < n; ++i) s.spawn(sleeper());
  co_await sleep(std::chrono::milliseconds(1));
  s.request_stop();
  co_await s.join();
}

task<void> short_sleeper() { co_await sleep(std::chrono::milliseconds(1)); }

// n sleeping tasks that all fire: add + fire, no cancellation
task<void> timers_fire(long n) {
  scope s(scope::errors::log);
  for (long i = 0; i < n; ++i) s.spawn(short_sleeper());
  co_await s.join();
}

task<int> ready_value() { co_return 1; }

// the success path of timeout(): the operation wins, the deadline is dropped
task<void> timeouts(long n) {
  long sum = 0;
  for (long i = 0; i < n; ++i) sum += co_await timeout(std::chrono::hours(1), ready_value());
  if (sum != n) throw std::runtime_error("timeout: wrong sum");
}

task<void> mutex_uncontended(long n) {
  async_mutex m;
  for (long i = 0; i < n; ++i) {
    co_await m.lock();
    m.unlock();
  }
}

task<void> locker(async_mutex& m, long n, long& counter) {
  for (long i = 0; i < n; ++i) {
    co_await m.lock();
    ++counter;
    co_await sleep(std::chrono::milliseconds(0));
    m.unlock();
  }
}

task<long> round_trips(std::size_t i, long n) {
  if (i != 0) co_return 0;
  long sum = 0;
  for (long k = 0; k < n; ++k) sum += co_await on_shard(1, [](long v) { return v + 1; }, k);
  co_return sum;
}

// The same round trip with a 64-byte string argument: an owning std::string the caller copies, or a
// std::string_view that on_shard copies for the callee. The two should cost the same.
task<long> string_trips(std::size_t i, long n, bool as_view) {
  if (i != 0) co_return 0;
  std::string data(64, 'x');
  long sum = 0;
  for (long k = 0; k < n; ++k) {
    if (as_view)
      sum += co_await on_shard(1, [](std::string_view s) { return long(s.size()); }, std::string_view(data));
    else
      sum += co_await on_shard(1, [](std::string s) { return long(s.size()); }, std::string(data));
  }
  co_return sum;
}

template <class F>
void timed(std::string_view what, long n, F f) {
  event_loop loop;
  auto t0 = bench_clock::now();
  loop.run(f(n));
  report(what, n, t0);
}

}  // namespace

int main(int argc, char** argv) {
  long scale = argc > 1 ? std::atol(argv[1]) : 1;
  timed("spawn: 1e6 alive at once", 1'000'000 * scale, spawn_wide);
  timed("spawn: batches of 64", 1'000'000 * scale, spawn_batches);
  timed("event ping-pong (per hand-off)", 1'000'000 * scale, [](long n) { return ping_pong(n / 2); });
  timed("semaphore ping-pong (no frame)", 1'000'000 * scale, [](long n) { return sem_ping_pong(n / 2); });
  timed("channel<long>(64) send+recv", 1'000'000 * scale, channel_flow);
  timed("timer: sleep + cancel", 200'000 * scale, timers);
  timed("timer: sleep 1 ms, fires", 200'000 * scale, timers_fire);
  timed("timeout(1h, ready value)", 200'000 * scale, timeouts);
  timed("async_mutex lock+unlock", 10'000'000 * scale, mutex_uncontended);
  {
    long n = 200'000 * scale;
    shards s({.threads = 2});
    auto t0 = bench_clock::now();
    s.run<long>([n](std::size_t i) { return round_trips(i, n); });
    report("on_shard round trip (2 shards)", n, t0);
  }
  for (bool as_view : {false, true}) {
    long n = 200'000 * scale;
    shards s({.threads = 2});
    auto t0 = bench_clock::now();
    s.run<long>([n, as_view](std::size_t i) { return string_trips(i, n, as_view); });
    report(as_view ? "on_shard, string_view(64) argument" : "on_shard, std::string(64) argument", n, t0);
  }
  {  // the same without polling before sleep: every message wakes a sleeping shard (as Tokio's
     // current_thread runtimes, which park at once)
    long n = 200'000 * scale;
    shards s({.threads = 2, .idle_poll = std::chrono::microseconds(0)});
    auto t0 = bench_clock::now();
    s.run<long>([n](std::size_t i) { return round_trips(i, n); });
    report("on_shard round trip (no idle poll)", n, t0);
  }
}
