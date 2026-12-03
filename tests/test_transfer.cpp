// Moving "unsafe" types between shards (plan 2026-11-20-cbot-cross-shard-transfer.md): shard_safe,
// copied views, frozen<T>, foreign<P>.
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;

namespace {

// ---- task 1: [[=cbot::shard_safe]] ----

struct [[= cbot::shard_safe{}]] counter {
  std::atomic<int>* hits;
  std::mutex* m;
};
struct plain_counter {
  std::atomic<int>* hits;
  std::mutex* m;
};
static_assert(shard_transferable<counter>, "shard_safe: the user vouches for the type");
static_assert(!shard_transferable<plain_counter>, "shard_safe: without it the pointers are rejected");
// a coroutine stop token points to its source on one loop (stopped plan, step 7)
static_assert(!shard_transferable<cbot::stop_token>, "stop_token stays on its shard");

task<int> shard_safe_suite(std::size_t i, std::atomic<int>& hits, std::mutex& m) {
  if (i != 0) co_return 0;
  co_return co_await on_shard(
      1,
      [](counter c) {
        std::lock_guard lock(*c.m);
        return c.hits->fetch_add(1) + 1 + int(shard_id()) * 10;
      },
      counter{&hits, &m});
}

// ---- views stay an error: the copy is written at the call (user's decision, 2026-11-21) ----

static_assert(!shard_transferable<std::string_view> && !shard_transferable<std::span<const int>> &&
              !shard_transferable<std::span<int>>);

// ---- task 3: frozen<T> ----

struct cfg {
  std::string name;
  std::vector<int> ids;
  std::optional<std::string> note;
};
struct holds_frozen {
  frozen<cfg> inner;
  int n = 0;
};
struct final_virtual final {
  virtual int f() const { return 1; }
  int x = 0;
};
struct virtual_dtor {  // not final: freeze builds exactly this type, so nothing is sliced in
  virtual ~virtual_dtor() = default;
  std::string s;
};
struct poly_base {
  virtual ~poly_base() = default;
};
struct with_mutable {
  mutable int cache = 0;
};
struct with_pointer {
  int* p = nullptr;
};
struct with_view {
  std::string_view v;
};
struct [[= cbot::shard_local{}]] local_only {
  int x = 0;
};
static_assert(freezable<int> && freezable<std::string> && freezable<std::map<std::string, std::vector<int>>>);
static_assert(freezable<cfg> && freezable<holds_frozen> && freezable<std::unique_ptr<const cfg>>);
static_assert(freezable<final_virtual> && freezable<virtual_dtor>);
static_assert(!freezable<with_mutable> && !freezable<with_pointer> && !freezable<with_view>);
static_assert(!freezable<std::unique_ptr<const poly_base>>, "an heir behind the pointer may add mutable state");
static_assert(!freezable<std::unique_ptr<int>>, "const is shallow: the pointee stays mutable");
static_assert(!freezable<std::shared_ptr<int>> && !freezable<std::shared_ptr<const cfg>>,
              "another owner may hold the same object as shared_ptr<U> and change it");
static_assert(!freezable<std::function<void()>>, "a call may change the captures");
static_assert(!freezable<local_only>);
static_assert(shard_transferable<frozen<cfg>>, "frozen<T> moves between shards");

task<long> read_frozen(std::size_t i, frozen<cfg> c) {
  (void)i;
  long sum = 0;
  for (int k = 0; k < 10'000; ++k) sum += c->ids[std::size_t(k) % c->ids.size()] + long(c->name.size());
  co_return sum;
}

task<long> frozen_suite(std::size_t i, std::array<long, 3>& sums) {
  if (i != 0) co_return 0;
  auto c = freeze(cfg{.name = "conf", .ids = {1, 2, 3}, .note = std::nullopt});
  scope s;
  for (std::size_t j = 1; j < 4; ++j)
    s.spawn([](std::size_t to, frozen<cfg> f, long& out) -> task<> {
      out = co_await on_shard(to, [](frozen<cfg> fz) { return read_frozen(shard_id(), fz); }, f);
    }(j, c, sums[j - 1]));
  co_await s.join();
  co_return c.use_count() == 1 ? 1 : 0;
}

std::atomic<int> g_tracked_dtors{0};
struct tracked {
  int id = 0;
  explicit tracked(int i) noexcept : id(i) {}
  tracked(tracked&& o) noexcept : id(std::exchange(o.id, 0)) {}
  ~tracked() {
    if (id) ++g_tracked_dtors;
  }
};

task<void> hold_a_while(frozen<tracked> t) {
  co_await sleep(std::chrono::milliseconds(5));
  (void)t->id;
}

task<int> destroyed_once_suite(std::size_t i) {
  if (i != 0) co_return 0;
  {
    auto t = freeze(tracked(7));
    for (std::size_t j = 1; j < 4; ++j) post_to_shard(j, [](frozen<tracked> f) { return hold_a_while(f); }, t);
  }
  int before = g_tracked_dtors.load();  // the copies on shards 1..3 are still alive
  for (int k = 0; k < 200 && g_tracked_dtors.load() == 0; ++k) co_await sleep(std::chrono::milliseconds(2));
  co_return before;
}

// ---- task 4: foreign<P> ----

std::array<std::atomic<std::thread::id>, 4> g_shard_thread;  // each shard's thread
task<void> note_thread(std::size_t i) {
  g_shard_thread[i] = std::this_thread::get_id();
  co_return;
}

std::atomic<int> g_resource_alive{0};
std::atomic<std::thread::id> g_resource_died_on;
struct resource {  // not transferable itself: it holds a pointer
  int* self_ptr = nullptr;
  int value = 0;
  explicit resource(int v) : value(v) {
    self_ptr = &value;
    ++g_resource_alive;
  }
  resource(const resource&) = delete;
  ~resource() {
    g_resource_died_on = std::this_thread::get_id();
    --g_resource_alive;
  }
};
static_assert(!shard_transferable<resource> && !shard_transferable<std::unique_ptr<resource>>);
static_assert(shard_transferable<foreign<std::unique_ptr<resource>>> && shard_transferable<foreign<std::shared_ptr<resource>>>);

// with() takes only a synchronous function: a suspended one could be overtaken by the delete that
// a destroyed handle sends home
task<int> async_fn(resource& r) { co_return r.value; }
constexpr auto async_with = [](resource& r) { return async_fn(r); };
constexpr auto sync_with = [](resource& r) { return r.value; };
template <class F>
concept can_call_with = requires(const foreign<std::unique_ptr<resource>>& f, F fn) { f.with(fn); };
static_assert(!can_call_with<decltype(async_with)> && can_call_with<decltype(sync_with)>);

struct foreign_report {
  std::size_t made_on = 99, ran_on = 99;
  int value = 0;
  bool moved_old_home = false;
  bool copy_same = false;
};

task<foreign<std::unique_ptr<resource>>> make_on(std::size_t n, int v) {
  co_return co_await on_shard(n, [](int x) { return foreign(std::make_unique<resource>(x)); }, v);
}

task<int> foreign_suite(std::size_t i, foreign_report& r) {
  co_await note_thread(i);
  if (i != 0) co_return 0;
  co_await sleep(std::chrono::milliseconds(5));  // every shard noted its thread
  {  // with_runs_at_home
    auto f = co_await make_on(2, 41);
    r.made_on = f.home();
    r.value = co_await f.with([](resource& x, int add) { return x.value + add; }, 1);
    r.ran_on = co_await f.with([](resource&) { return shard_id(); });
    // destroyed_at_home: the handle dies here on shard 0
  }
  for (int k = 0; k < 100 && g_resource_alive != 0; ++k) co_await sleep(std::chrono::milliseconds(1));
  {  // move_assign_sends_old_home
    auto a = co_await make_on(1, 1);
    auto b = co_await make_on(3, 3);
    a = std::move(b);  // the object on shard 1 goes home and dies there
    for (int k = 0; k < 100 && g_resource_alive != 1; ++k) co_await sleep(std::chrono::milliseconds(1));
    r.moved_old_home = g_resource_alive == 1 && g_resource_died_on.load() == g_shard_thread[1].load() && a.home() == 3;
  }
  for (int k = 0; k < 100 && g_resource_alive != 0; ++k) co_await sleep(std::chrono::milliseconds(1));
  {  // copy_shared: a second handle to the same object, made here (the count is atomic)
    auto s = co_await on_shard(2, []() { return foreign(std::make_shared<resource>(5)); });
    auto c = s.copy();
    auto addr = [](resource& x) { return reinterpret_cast<std::uintptr_t>(&x); };
    auto a1 = co_await s.with(addr);
    auto a2 = co_await c.with(addr);
    r.copy_same = c.home() == 2 && a1 == a2;
  }
  co_return 1;
}

// with_stopped_caller: the caller is stopped while fn runs at home; its handle is destroyed then and
// sends the object home to die. The delete must not overtake fn.
std::atomic<bool> g_fn_saw_dead{false};
task<void> stopped_with(foreign<std::unique_ptr<resource>> f) {
  (void)co_await f.with([](resource& x) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (g_resource_alive == 0) g_fn_saw_dead = true;
    return x.value;
  });
}

task<int> stopped_with_suite(std::size_t i, bool& second_ok) {
  if (i != 0) co_return 0;
  {
    scope s(scope::errors::log);
    s.spawn(stopped_with(co_await make_on(1, 7)));
    co_await sleep(std::chrono::milliseconds(2));  // the with() call is on its way
    s.request_stop();
    co_await s.join();
  }
  for (int k = 0; k < 100 && g_resource_alive != 0; ++k) co_await sleep(std::chrono::milliseconds(1));
  auto f = co_await make_on(1, 8);
  second_ok = co_await f.with([](resource& x) { return x.value; }) == 8;
  co_return 1;
}

// foreign_in_task_destroyed_by_shard_stop: a task that ignores the stop holds a handle; when the
// shards give up waiting for it, its frame is destroyed while every shard still serves its inbox,
// so the object dies at home.
task<void> nap() { co_await sleep(std::chrono::hours(1)); }
task<void> hold_and_ignore_stop(foreign<std::unique_ptr<resource>> f) {
  co_await detail::unstoppable(nap());
  (void)f;
}
task<int> shard_stop_suite(std::size_t i) {
  co_await note_thread(i);
  if (i != 1) co_return 0;
  spawn(hold_and_ignore_stop(co_await make_on(2, 9)));
  co_await sleep(std::chrono::milliseconds(5));
  shards::current()->stop();
  co_return 1;
}

// with_overtaken_by_delete_from_third_shard: shard 2 calls with() on an object at home 1, then hands
// the handle to shard 0, which destroys it. The delete travels 0 -> 1 and the call 2 -> 1; home must
// still run the call before the delete (the call was sent first).
// with_overtaken_by_delete_at_home: the same, but shard 0 passes the handle on to its home, where it
// is destroyed on the spot.
std::atomic<bool> g_with_saw_dead{false};
std::atomic<bool> g_with_sent{false};
task<int> third_shard_suite(std::size_t i, bool via_home) {
  if (i != 0) co_return 0;
  auto f = co_await make_on(1, 7);
  co_await on_shard(2, [](foreign<std::unique_ptr<resource>> h, bool home_last) -> task<void> {
    // home is busy, and takes its inbox from shard 0 before shard 2 once it is back
    post_to_shard(1, [] { std::this_thread::sleep_for(std::chrono::milliseconds(50)); });
    scope s(scope::errors::log);
    s.spawn([](const foreign<std::unique_ptr<resource>>& r) -> task<void> {
      g_with_sent = true;  // with() sends its call before this frame next suspends
      (void)co_await r.with([](resource& x) {
        if (g_resource_alive == 0) g_with_saw_dead = true;
        return x.value;
      });
    }(h));
    while (!g_with_sent) co_await yield();  // the call is in 2 -> 1 (any ready order)
    if (home_last)
      post_to_shard(0, [](foreign<std::unique_ptr<resource>> g) {
        post_to_shard(1, [](foreign<std::unique_ptr<resource>>) {}, std::move(g));  // destroyed at home
      }, std::move(h));
    else
      post_to_shard(0, [](foreign<std::unique_ptr<resource>>) {}, std::move(h));  // destroyed on shard 0
    co_await s.join();
  }, std::move(f), via_home);
  co_return 1;
}

}  // namespace

int main() {
  {  // shard_safe_crosses_shards
    std::atomic<int> hits{0};
    std::mutex m;
    shards s({.threads = 2});
    auto r = s.run<int>([&](std::size_t i) { return shard_safe_suite(i, hits, m); });
    expect(r == 11 && hits == 1, std::format("shard_safe_crosses_shards: {} (want 11)", r));
  }
  {  // frozen_read_by_four_shards (TSan: no report)
    std::array<long, 3> sums{};
    shards s({.threads = 4});
    auto last = s.run<long>([&](std::size_t i) { return frozen_suite(i, sums); });
    long want = (10'000 / 3) * (1 + 2 + 3) + 1 + 4 * 10'000;  // ids cycle 1,2,3 (one extra 1), name 4
    expect(sums == std::array<long, 3>{want, want, want} && last == 1,
           std::format("frozen_read_by_four_shards: {} {} {} (want {}), sole owner after {}", sums[0], sums[1], sums[2], want, last));
  }
  {  // frozen_destroyed_once
    shards s({.threads = 4});
    auto before = s.run<int>([](std::size_t i) { return destroyed_once_suite(i); });
    expect(before == 0 && g_tracked_dtors == 1,
           std::format("frozen_destroyed_once: {} before the last copy, {} in all", before, g_tracked_dtors.load()));
  }
  {  // with_runs_at_home, destroyed_at_home, move_assign_sends_old_home, copy_shared
    foreign_report r;
    shards s({.threads = 4});
    s.run<int>([&](std::size_t i) { return foreign_suite(i, r); });
    expect(r.made_on == 2 && r.ran_on == 2 && r.value == 42, std::format("with_runs_at_home: home {}, ran on {}, {}", r.made_on, r.ran_on, r.value));
    expect(r.moved_old_home, "move_assign_sends_old_home");
    expect(r.copy_same, "copy_shared: the copy reaches the same object at the same home");
    expect(g_resource_alive == 0, std::format("foreign: every object destroyed ({} left)", g_resource_alive.load()));
  }
  {  // destroyed_at_home, on its own: the last object of the run above died on its home thread
    g_resource_alive = 0;
    shards s({.threads = 4});
    s.run<int>([](std::size_t i) -> task<int> {
      co_await note_thread(i);
      if (i != 0) co_return 0;
      { auto f = co_await make_on(3, 1); }
      for (int k = 0; k < 100 && g_resource_alive != 0; ++k) co_await sleep(std::chrono::milliseconds(1));
      co_return 0;
    });
    expect(g_resource_died_on.load() == g_shard_thread[3].load(), "destroyed_at_home: the destructor ran on shard 3's thread");
  }
  for (bool via_home : {true, false}) {  // with_overtaken_by_delete_from_third_shard / _at_home
    g_resource_alive = 0;
    g_with_saw_dead = false;
    g_with_sent = false;
    shards s({.threads = 3});
    s.run<int>([&](std::size_t i) { return third_shard_suite(i, via_home); });
    expect(!g_with_saw_dead && g_resource_alive == 0,
           std::format("with_overtaken_by_delete_{}: with ran on a destroyed object {}, alive {}",
                       via_home ? "at_home" : "from_third_shard", g_with_saw_dead.load(), g_resource_alive.load()));
  }
  {  // with_stopped_caller
    bool second_ok = false;
    shards s({.threads = 2});
    s.run<int>([&](std::size_t i) { return stopped_with_suite(i, second_ok); });
    expect(!g_fn_saw_dead && second_ok && g_resource_alive == 0,
           std::format("with_stopped_caller: fn after the delete {}, next with {}, alive {}", g_fn_saw_dead.load(), second_ok, g_resource_alive.load()));
  }
  {  // foreign_in_task_destroyed_by_shard_stop
    shards s({.threads = 4, .drain_timeout = std::chrono::milliseconds(50)});
    try {
      s.run<int>([](std::size_t i) { return shard_stop_suite(i); });
    } catch (const cancelled&) {
    }
    expect(g_resource_alive == 0 && g_resource_died_on.load() == g_shard_thread[2].load(),
           std::format("foreign_in_task_destroyed_by_shard_stop: alive {}, died at home {}", g_resource_alive.load(),
                       g_resource_died_on.load() == g_shard_thread[2].load()));
  }
  return finish();
}
