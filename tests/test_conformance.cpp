// The core against what coroutine runtimes are held to (review 2026-11-20): ordering, scheduling
// and cancellation points, cancellation and destruction in every wait, lifetime rules.
import std;
import cbot.core;
import cbot.net.socket;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

task<void> record_after(std::chrono::milliseconds d, int id, std::vector<int>& armed, std::vector<int>& out) {
  armed.push_back(id);  // the timer is armed right after this, in this same turn
  co_await sleep(d);
  out.push_back(id);
}

void equal_deadlines_fire_in_order() {
  event_loop loop;
  loop.use_manual_time();
  std::vector<int> armed, order;
  scope s(scope::errors::log);
  for (int i = 0; i < 100; ++i) s.spawn(record_after(10ms, i, armed, order));
  loop.advance(0ms);  // every sleeper armed its timer, all for the same instant
  loop.advance(10ms);
  expect(armed.size() == 100 && order == armed, "equal_deadlines_fire_in_order: timers with one deadline fire as armed");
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
  if (std::getenv("CBOT_TEST_SHUFFLE")) return;  // checks the order the shuffle is there to break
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

// Each probe awaits something that is ready right away, in a scope whose stop was requested. The
// op is shielded so that it starts at all: the check under test is the primitive's own.
task<void> probe(task<void> op, int& cancelled_count) {
  if (!co_await stopped_as_optional(detail::shield(std::move(op)))) ++cancelled_count;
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

// ---- task 4: the conformance matrix ----

task<void> catch_cancelled(task<void> t, bool& seen) { seen = !co_await stopped_as_optional(std::move(t)); }

// One wait of each kind, suspended until something else happens.
task<void> wait_sleep() { co_await sleep(1h); }
task<void> hold(async_mutex& m) { co_await m.lock(); }
task<void> wait_event(event& ev) { co_await ev.wait(); }
task<void> wait_event_for(event& ev) { (void)co_await ev.wait(1h); }
task<void> wait_lock(async_mutex& m) {
  co_await m.lock();
  m.unlock();
}
task<void> wait_lock_for(async_mutex& m) {
  if (co_await m.lock_for(1h)) m.unlock();
}
task<void> wait_acquire(semaphore& sem) {
  co_await sem.acquire();
  sem.release();
}
task<void> wait_send(channel<int>& ch) { co_await ch.send(7); }
task<void> wait_recv(channel<int>& ch) { (void)co_await ch.recv(); }
task<void> wait_join(scope& inner) { co_await inner.join(); }
async_generator<int> slow_numbers() {
  co_await sleep(1h);
  co_yield 1;
}
task<void> wait_next() {
  auto g = slow_numbers();
  (void)co_await g.next();
}
task<void> wait_read(net::tcp_socket& s) {
  std::array<char, 16> buf{};
  (void)co_await s.read(buf);
}

// The objects every wait of the matrix uses; each check after the wait proves the primitive works.
struct fixture {
  event ev;
  async_mutex m;            // held by the test: waiters queue
  semaphore sem{0};         // no units: acquire waits
  channel<int> full{1};     // one item: send waits
  channel<int> empty{1};    // recv waits
  scope inner{scope::errors::log};
};

task<void> health_check(fixture& f, std::string& failures) {
  if (!f.m.locked()) failures += " mutex-unlocked-early";
  f.m.unlock();
  if (f.m.locked()) failures += " mutex-stuck";
  f.sem.release();
  if (f.sem.available() != 1) failures += std::format(" semaphore={}", f.sem.available());
  auto item = co_await f.full.recv();
  if (item != 1 || f.full.size() != 0) failures += " channel-full";
  co_await f.empty.send(3);
  if (f.empty.size() != 1) failures += " channel-empty";
  f.ev.set();
  co_await f.ev.wait();
  f.inner.request_stop();
  co_await f.inner.join();
}

template <class Make>
void matrix_case(std::string_view name, Make make) {
  long frames = live_frames();
  for (bool destroy : {false, true}) {
    event_loop loop;
    fixture f;
    loop.run(f.full.send(1));
    loop.run(hold(f.m));
    f.inner.spawn(wait_sleep());
    bool seen = false;
    {
      scope s(scope::errors::log);
      s.spawn(catch_cancelled(make(f), seen));
      loop.run(sleep(2ms));  // suspended in its wait now
      if (!destroy) {
        s.request_stop();
        loop.run(s.join());
        expect(seen && s.active() == 0, std::format("cancel_while_suspended_{}: cancelled", name));
      }
    }  // destroy: ~scope destroys the waiting frame
    std::string failures;
    loop.run(health_check(f, failures));
    expect(failures.empty(), std::format("{}_while_suspended_{}: primitives intact after ({})",
                                         destroy ? "destroy" : "cancel", name, failures));
  }
  if (frames >= 0) expect(live_frames() == frames, std::format("matrix {}: no frame left ({})", name, live_frames() - frames));
}

void socket_case() {
  for (bool destroy : {false, true}) {
    event_loop loop;
    auto listener = net::tcp_listener::bind("127.0.0.1", 0);
    auto client = loop.run(net::tcp_socket::connect("127.0.0.1", listener.port()));
    auto server = loop.run(listener.accept());
    bool seen = false;
    {
      scope s(scope::errors::log);
      s.spawn(catch_cancelled(wait_read(server), seen));
      loop.run(sleep(2ms));
      if (!destroy) {
        s.request_stop();
        loop.run(s.join());
        expect(seen, "cancel_while_suspended_socket_read: cancelled");
      }
    }
    loop.run(client.write_all("x"));
    std::array<char, 4> buf{};
    auto n = loop.run(server.read(buf));
    expect(n == 1 && buf[0] == 'x', std::format("{}_while_suspended_socket_read: the socket reads again",
                                                destroy ? "destroy" : "cancel"));
  }
}

task<int> slow_remote(int v) {
  co_await sleep(30ms);
  co_return v;
}

task<void> shard_case_body(std::size_t i, int& seen_count) {
  if (i != 0) co_return;
  for (bool destroy : {false, true}) {
    bool seen = false;
    {
      scope s(scope::errors::log);
      s.spawn(catch_cancelled(
          []() -> task<void> { (void)co_await on_shard(1, [](int v) { return slow_remote(v); }, 5); }(), seen));
      co_await sleep(2ms);
      if (!destroy) {
        s.request_stop();
        co_await s.join();
        seen_count += seen;
      }
    }
    co_await sleep(50ms);  // the remote finishes and replies to a caller that is gone
  }
  auto v = co_await on_shard(1, [](int x) { return slow_remote(x); }, 9);
  if (v == 9) seen_count += 10;
}

void on_shard_case() {
  shards rt({.threads = 2});
  int seen = 0;
  rt.run<void>([&](std::size_t i) { return shard_case_body(i, seen); });
  expect(seen == 11, std::format("on_shard: cancelled caller resumes with cancelled, a destroyed one is skipped, the next call works ({})", seen));
}

// Completion and cancellation in the same turn: exactly one outcome (resumed or stopped), nothing
// lost.
task<void> lock_and_count(async_mutex& m, int& resumed) {
  co_await m.lock();
  ++resumed;
  m.unlock();
}

task<void> take_and_count(async_mutex& m, int& resumed, bool& was_cancelled) {
  if (!co_await stopped_as_optional(lock_and_count(m, resumed))) {
    ++resumed;
    was_cancelled = true;
  }
}

task<void> acquire_then_count(semaphore& sem, int& resumed) {
  co_await sem.acquire();
  ++resumed;
  sem.release();
}

task<void> acquire_and_count(semaphore& sem, int& resumed) {
  if (!co_await stopped_as_optional(acquire_then_count(sem, resumed))) ++resumed;
}

task<void> wait_and_count(event& ev, int& resumed) {
  (void)co_await stopped_as_optional(ev.wait());
  ++resumed;
}

void complete_and_cancel_same_turn() {
  for (bool stop_first : {false, true}) {
    event_loop loop;
    async_mutex m;
    semaphore sem(0);
    event ev;
    loop.run(hold(m));
    int resumed_m = 0, resumed_s = 0, resumed_e = 0;
    bool m_cancelled = false;
    scope s(scope::errors::log);
    s.spawn(take_and_count(m, resumed_m, m_cancelled));
    s.spawn(acquire_and_count(sem, resumed_s));
    s.spawn(wait_and_count(ev, resumed_e));
    loop.run(sleep(2ms));
    if (stop_first) s.request_stop();
    m.unlock();     // hands the mutex to the waiter, unless it was cancelled
    sem.release();  // hands the unit over, unless the waiter was cancelled
    ev.set();
    if (!stop_first) s.request_stop();
    loop.run(s.join());
    expect(resumed_m == 1 && resumed_s == 1 && resumed_e == 1,
           std::format("complete_and_cancel_same_turn ({}): one resumption each ({} {} {})",
                       stop_first ? "stop first" : "completion first", resumed_m, resumed_s, resumed_e));
    expect(!m.locked() && sem.available() == 1,
           std::format("complete_and_cancel_same_turn ({}): mutex free, unit kept", stop_first ? "stop first" : "completion first"));
  }
}

// ---- lifetime (cppcoro's task and generator tests) ----

struct counted {
  static inline int constructed = 0, copies = 0, moves = 0, destroyed = 0;
  static void reset() { constructed = copies = moves = destroyed = 0; }
  static int alive() { return constructed + copies + moves - destroyed; }
  counted() { ++constructed; }
  counted(const counted&) { ++copies; }
  counted(counted&&) noexcept { ++moves; }
  ~counted() { ++destroyed; }
};

task<void> mark(bool& started) {
  started = true;
  co_return;
}
task<void> take(counted) { co_return; }
task<counted> make_counted() { co_return counted{}; }
task<int> one() { co_return 1; }
task<long> many_sync_completions(long n) {
  long sum = 0;
  for (long i = 0; i < n; ++i) sum += co_await one();
  co_return sum;
}
async_generator<int> count_up(int n) {
  for (int i = 0; i < n; ++i) co_yield i;
}
task<long> drain(int n) {
  long sum = 0;
  auto g = count_up(n);
  while (auto v = co_await g.next()) sum += *v;
  co_return sum;
}
async_generator<int> holding_local() {
  counted c;
  co_yield 1;
  co_yield 2;
}
task<void> take_first(int& got) {
  auto g = holding_local();
  got = *co_await g.next();
}  // g destroyed while suspended at the second yield

void lifetime() {
  event_loop loop;
  bool started = false;
  {
    auto t = mark(started);
    expect(!started, "task_is_lazy: nothing runs before co_await");
    loop.run(std::move(t));
    expect(started, "task_is_lazy: runs when awaited");
  }
  counted::reset();
  { auto t = take(counted{}); }
  expect(counted::alive() == 0, "unawaited_task_destroys_arguments");
  counted::reset();
  loop.run(take(counted{}));
  expect(counted::copies == 0 && counted::moves == 1 && counted::alive() == 0,
         std::format("by_value_parameter_moved_once: {} copies, {} moves", counted::copies, counted::moves));
  counted::reset();
  {
    auto t = make_counted();
    loop.run([](task<counted> x) -> task<void> { (void)co_await std::move(x); }(std::move(t)));
  }
  expect(counted::alive() == 0, std::format("result_destroyed_with_task: {} alive", counted::alive()));
  // sanitizers disable the tail calls symmetric transfer relies on: they set a small CBOT_TEST_DEEP
  long deep = std::getenv("CBOT_TEST_DEEP") ? std::atol(std::getenv("CBOT_TEST_DEEP")) : 1'000'000;
  expect(loop.run(many_sync_completions(deep)) == deep, "million_sync_completions_no_stack_overflow");
  expect(loop.run(drain(int(deep))) == long(deep) * (deep - 1) / 2, "generator_million_sync_yields");
  counted::reset();
  int got = 0;
  loop.run(take_first(got));
  expect(got == 1 && counted::alive() == 0, "generator_early_destroy_destroys_locals");
}

// ---- structured concurrency (Trio nurseries, Kotlin scopes) ----

task<void> fail_after(std::chrono::milliseconds d) {
  co_await sleep(d);
  throw std::runtime_error("a");
}

// Asynchronous cleanup after a stop: intercept it, run the cleanup shielded, pass the stop on.
task<void> cleanup_on_cancel(bool& cleaned) {
  if (!co_await stopped_as_optional(sleep(1h))) {
    co_await detail::unstoppable(offload([] { std::this_thread::sleep_for(10ms); }));  // cleanup that takes a while
    cleaned = true;
    co_await just_stopped();
  }
}

task<void> stops_itself() {
  co_await sleep(1ms);
  co_await just_stopped();
}

task<void> nested(bool& seen) {
  scope inner;
  inner.spawn(catch_cancelled(wait_sleep(), seen));
  co_await inner.join();
}

task<void> fail_while_cancelled() {
  if (!co_await stopped_as_optional(sleep(1h))) throw std::runtime_error("b");
}

void structured() {
  event_loop loop;
  {
    bool cleaned = false;
    scope s;
    s.spawn(fail_after(1ms));
    s.spawn(cleanup_on_cancel(cleaned));
    std::string what;
    try {
      loop.run(s.join());
    } catch (const std::runtime_error& e) {
      what = e.what();
    }
    expect(what == "a" && cleaned && s.active() == 0,
           "child_failure_cancels_siblings_and_parent_waits: first failure out, sibling's cleanup done first");
  }
  {
    scope s;
    s.spawn(stops_itself());
    s.spawn(sleep(2ms));
    bool threw = false;
    try {
      loop.run(s.join());
    } catch (...) {
      threw = true;
    }
    expect(!threw, "stopped_child_is_not_a_failure");
  }
  {
    bool seen = false;
    scope outer;
    outer.spawn(nested(seen));
    loop.run(sleep(2ms));
    outer.request_stop();
    try {
      loop.run(outer.join());
    } catch (...) {
    }
    expect(seen && outer.active() == 0, "outer_cancel_reaches_nested_scope");
  }
  {
    scope s;
    s.spawn(fail_after(1ms));
    s.spawn(fail_while_cancelled());
    std::string what;
    int caught = 0;
    try {
      loop.run(s.join());
    } catch (const std::runtime_error& e) {
      what = e.what();
      ++caught;
    }
    expect(caught == 1 && what == "a", std::format("failure_during_cancellation_reported_once: '{}'", what));
  }
}

// ---- task 5: I/O is served while the ready queue never empties ----

task<void> spin(const bool& stop) {
  while (!stop) co_await yield();
}

task<void> read_one(net::tcp_socket& s, bool& stop, std::chrono::steady_clock::time_point& got) {
  std::array<char, 4> buf{};
  (void)co_await s.read(buf);
  got = std::chrono::steady_clock::now();
  stop = true;
}

task<void> write_later(net::tcp_socket& c) {
  co_await sleep(1ms);
  co_await c.write_all("x");
}

void io_not_starved_by_busy_queue() {
  event_loop loop;
  auto listener = net::tcp_listener::bind("127.0.0.1", 0);
  auto client = loop.run(net::tcp_socket::connect("127.0.0.1", listener.port()));
  auto server = loop.run(listener.accept());
  bool stop = false;
  auto t0 = std::chrono::steady_clock::now();
  auto got = t0;
  scope s(scope::errors::log);
  s.spawn(spin(stop));
  s.spawn(spin(stop));
  s.spawn(read_one(server, stop, got));
  s.spawn(write_later(client));
  loop.run(s.join());
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(got - t0).count();
  expect(ms < 100, std::format("io_not_starved_by_busy_queue: read after {} ms", ms));
}

// ---- stopped plan, task 0: I/O is polled per resumptions, not per loop turn ----

task<void> write_and_mark(net::tcp_socket& c, std::uint64_t& written_at) {
  co_await sleep(1ms);
  co_await c.write_all("x");  // loopback: the byte is readable as soon as this returns
  written_at = event_loop::current().resumed();
}

task<void> read_and_mark(net::tcp_socket& s, bool& stop, std::uint64_t& read_at) {
  std::array<char, 4> buf{};
  (void)co_await s.read(buf);
  read_at = event_loop::current().resumed();
  stop = true;
}

// A wide batch (10^4 coroutines ready on every turn): the socket must be served within a couple of
// batches. Polling once per 61 turns would let ~61 batches (6*10^5 resumptions) pass first.
// Counted in resumptions, not milliseconds, so sanitizer builds give the same answer.
void io_not_starved_by_wide_batch() {
  constexpr int width = 10'000;
  event_loop loop;
  auto listener = net::tcp_listener::bind("127.0.0.1", 0);
  auto client = loop.run(net::tcp_socket::connect("127.0.0.1", listener.port()));
  auto server = loop.run(listener.accept());
  bool stop = false;
  std::uint64_t written_at = 0, read_at = 0;
  scope s(scope::errors::log);
  for (int i = 0; i < width; ++i) s.spawn(spin(stop));
  s.spawn(read_and_mark(server, stop, read_at));
  s.spawn(write_and_mark(client, written_at));
  loop.run(s.join());
  auto waited = read_at - written_at;
  expect(written_at > 0 && read_at > written_at && waited < 3 * width,
         std::format("io_not_starved_by_wide_batch: read {} resumptions after the write (want < {})", waited, 3 * width));
}

// ---- task 7: timeout() on its fast path ----

task<int> five() { co_return 5; }

void timeout_fast_value_leaves_no_timer() {
  long frames = live_frames();
  event_loop loop;
  loop.use_manual_time();
  int v = 0;
  scope s(scope::errors::log);
  s.spawn([](int& out) -> task<void> { out = co_await timeout(1h, five()); }(v));
  loop.advance(0ms);
  loop.advance(2h);  // a deadline left behind would fire now, into a finished frame
  expect(v == 5 && s.active() == 0, "timeout_fast_value_leaves_no_timer: value");
  if (frames >= 0) expect(live_frames() == frames, "timeout_fast_value_leaves_no_timer: no frame left");
}

// ---- stopped plan, task 5: timeout() on its slow paths ----

// The deadline passes while the operation waits in each primitive: timeout_error, the primitive
// works afterwards, no frame is left.
template <class Make>
void timeout_case(std::string_view name, Make make) {
  long frames = live_frames();
  {
    event_loop loop;
    fixture f;
    loop.run(f.full.send(1));
    loop.run(hold(f.m));
    f.inner.spawn(wait_sleep());
    expect_throws<timeout_error>([&] { loop.run(timeout(5ms, make(f))); }, std::format("timeout_expires_in_{}", name));
    std::string failures;
    loop.run(health_check(f, failures));
    expect(failures.empty(), std::format("timeout_expires_in_{}: primitives intact after ({})", name, failures));
  }
  if (frames >= 0) expect(live_frames() == frames, std::format("timeout_expires_in_{}: no frame left", name));
}

void timeout_expires_in_socket() {
  event_loop loop;
  auto listener = net::tcp_listener::bind("127.0.0.1", 0);
  auto client = loop.run(net::tcp_socket::connect("127.0.0.1", listener.port()));
  auto server = loop.run(listener.accept());
  expect_throws<timeout_error>([&] { loop.run(timeout(5ms, wait_read(server))); }, "timeout_expires_in_socket_read");
  loop.run(client.write_all("x"));
  std::array<char, 4> buf{};
  auto n = loop.run(server.read(buf));
  expect(n == 1 && buf[0] == 'x', "timeout_expires_in_socket_read: the socket reads again");
}

task<void> timeout_on_shard_body(std::size_t i, int& outcome) {
  if (i != 0) co_return;
  try {
    (void)co_await timeout(5ms, on_shard(1, [](int v) { return slow_remote(v); }, 5));
  } catch (const timeout_error&) {
    outcome = 1;
  }
  if (co_await on_shard(1, [](int v) { return slow_remote(v); }, 9) == 9) outcome += 10;
}

void timeout_expires_in_on_shard() {
  shards rt({.threads = 2});
  int outcome = 0;
  rt.run<void>([&](std::size_t i) { return timeout_on_shard_body(i, outcome); });
  expect(outcome == 11, std::format("timeout_expires_in_on_shard: timeout_error, the next call works ({})", outcome));
}

task<void> forever_task() { co_await sleep(1h); }

task<void> timeout_caller(std::optional<bool>& out) { out = co_await stopped_as_optional(timeout(1h, forever_task())); }

void timeout_caller_stopped() {
  event_loop loop;
  std::optional<bool> out;
  scope s(scope::errors::log);
  s.spawn(timeout_caller(out));
  loop.run(sleep(1ms));
  s.request_stop();
  loop.run(s.join());
  expect(out == false, "timeout_caller_stopped: the caller is stopped, not timed out");
}

long g_tick_ms = -1;
task<void> tick_after(std::chrono::milliseconds d) {
  auto t0 = std::chrono::steady_clock::now();
  co_await sleep(d);
  g_tick_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}

void timeout_over_offload_does_not_block() {
  event_loop loop;
  scope s(scope::errors::log);
  s.spawn(tick_after(20ms));
  auto t0 = std::chrono::steady_clock::now();
  // offload cannot be stopped: the job runs to its end and its value is returned (as Trio's
  // fail_after when the operation completes anyway); what matters is that the loop is not blocked
  auto v = loop.run(timeout(10ms, offload([] {
    std::this_thread::sleep_for(200ms);
    return 4;
  })));
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  loop.run(s.join());
  expect(g_tick_ms >= 0 && g_tick_ms < 100,
         std::format("timeout_over_offload_does_not_block: a 20 ms sleep took {} ms (the loop was free)", g_tick_ms));
  expect(v == 4 && ms >= 150, std::format("timeout_over_offload_does_not_block: the job's value after the job ({} ms)", ms));
}

// A caller stopped while `t` waits in offload, then the deadline passes: the caller ends stopped,
// not with timeout_error (review 2026-11-21, N3).
task<int> offload_then_yield() {
  co_await offload([] { std::this_thread::sleep_for(50ms); });
  co_await yield();  // the first point where `t` sees the stop
  co_return 1;
}
task<void> stopped_timeout_caller(int& outcome) {  // 0 value, 1 timeout_error, 2 stopped
  try {
    auto r = co_await stopped_as_optional(timeout(10ms, offload_then_yield()));
    outcome = r ? 0 : 2;
  } catch (const timeout_error&) {
    outcome = 1;
  }
}
void timeout_caller_stopped_during_offload() {
  event_loop loop;
  int outcome = -1;
  scope s(scope::errors::log);
  s.spawn(stopped_timeout_caller(outcome));
  loop.run(sleep(5ms));
  s.request_stop();
  loop.run(s.join());
  expect(outcome == 2, std::format("timeout_caller_stopped_during_offload: outcome {} (want 2: stopped)", outcome));
}

// destroy_tasks with a scope inside a destroyed frame: the inner scope goes away while the loop
// destroys the outer one's children (review fix during the transfer plan, task 4).
task<void> nap_forever() { co_await sleep(1h); }
task<void> nested_holder() {
  scope inner(scope::errors::log);
  inner.spawn(detail::unstoppable(nap_forever()));
  co_await detail::unstoppable(nap_forever());
}
void destroy_tasks_with_nested_scope() {
  long frames = live_frames();
  {
    event_loop loop;
    scope outer(scope::errors::log);
    outer.spawn(nested_holder());
    loop.run(sleep(1ms));  // the outer child runs and the inner scope registers after the outer one
    loop.destroy_tasks();
    expect(loop.live_tasks() == 0 && outer.active() == 0, std::format("destroy_tasks_with_nested_scope: {} left", loop.live_tasks()));
  }
  if (frames >= 0) expect(live_frames() == frames, "destroy_tasks_with_nested_scope: no frame left");
}

}  // namespace

int main() {
  equal_deadlines_fire_in_order();
  yield_interleaves();
  busy_loop_with_yield_lets_timers_run();
  ready_awaits_are_cancellation_points();
  matrix_case("sleep", [](fixture&) { return wait_sleep(); });
  matrix_case("event_wait", [](fixture& f) { return wait_event(f.ev); });
  matrix_case("event_wait_timeout", [](fixture& f) { return wait_event_for(f.ev); });
  matrix_case("mutex_lock", [](fixture& f) { return wait_lock(f.m); });
  matrix_case("mutex_lock_for", [](fixture& f) { return wait_lock_for(f.m); });
  matrix_case("semaphore_acquire", [](fixture& f) { return wait_acquire(f.sem); });
  matrix_case("channel_send", [](fixture& f) { return wait_send(f.full); });
  matrix_case("channel_recv", [](fixture& f) { return wait_recv(f.empty); });
  matrix_case("scope_join", [](fixture& f) { return wait_join(f.inner); });
  matrix_case("generator_next", [](fixture&) { return wait_next(); });
  socket_case();
  on_shard_case();
  complete_and_cancel_same_turn();
  lifetime();
  structured();
  io_not_starved_by_busy_queue();
  io_not_starved_by_wide_batch();
  timeout_fast_value_leaves_no_timer();
  timeout_case("sleep", [](fixture&) { return wait_sleep(); });
  timeout_case("event", [](fixture& f) { return wait_event(f.ev); });
  timeout_case("mutex", [](fixture& f) { return wait_lock(f.m); });
  timeout_case("semaphore", [](fixture& f) { return wait_acquire(f.sem); });
  timeout_case("channel_send", [](fixture& f) { return wait_send(f.full); });
  timeout_case("channel_recv", [](fixture& f) { return wait_recv(f.empty); });
  timeout_expires_in_socket();
  timeout_expires_in_on_shard();
  timeout_caller_stopped();
  timeout_over_offload_does_not_block();
  timeout_caller_stopped_during_offload();
  destroy_tasks_with_nested_scope();
  return finish();
}
