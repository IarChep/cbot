// Shard runtime: threads with a loop each, shard ids, key distribution (spec phase 4, part B).
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;

namespace {

struct seen {
  std::mutex m;
  std::set<std::size_t> ids;
  std::set<std::thread::id> threads;
  bool ids_match = true;
};

task<std::size_t> report(std::size_t i, seen& s) {
  std::lock_guard lock(s.m);
  if (shard_id() != i || shard_count() != 4) s.ids_match = false;
  s.ids.insert(shard_id());
  s.threads.insert(std::this_thread::get_id());
  co_return i;
}

task<std::thread::id> thread_of() { co_return std::this_thread::get_id(); }

// ---- on_shard / post_to_shard ----

struct ok_struct {
  std::string name;
  std::optional<int> age;
};
struct view_struct {
  std::string_view name;
};
struct [[=shard_local{}]] local_struct {
  int x;
};
static_assert(!shard_transferable<std::string_view>);
static_assert(!shard_transferable<int*>);
static_assert(!shard_transferable<std::span<int>>);
static_assert(!shard_transferable<std::shared_ptr<int>>);
static_assert(!shard_transferable<local_struct>);
static_assert(!shard_transferable<view_struct>);
static_assert(shard_transferable<std::vector<std::string>>);
static_assert(shard_transferable<ok_struct>);
static_assert(shard_transferable<std::unique_ptr<ok_struct>>);

std::atomic<int> remote_finished{0};
std::atomic<int> posted_ran{0};

task<void> remote_sleep_caller(bool& cancelled_seen) {
  cancelled_seen = !co_await stopped_as_optional(on_shard(1, []() -> task<void> {
    co_await sleep(std::chrono::milliseconds(50));
    ++remote_finished;
  }));
}

task<long> stress(std::size_t i, int calls) {
  long sum = 0;
  std::uint64_t r = i * 7919 + 1;
  for (int k = 0; k < calls; ++k) {
    r = r * 6364136223846793005ull + 1442695040888963407ull;
    auto to = std::size_t(r >> 33) % shard_count();
    auto v = co_await on_shard(to, [](int x) -> task<int> { co_return x + 1; }, k);
    sum += v;
  }
  co_return sum;
}

struct calls_result {
  int doubled = 0;
  bool back_home = false;
  bool threw = false;
  bool cancelled = false;
  int plain = 0;
};

task<long> on_shard_suite(std::size_t i, calls_result& out, std::array<long, 4>& sums, int calls) {
  if (i == 0) {
    out.doubled = co_await on_shard(2, [](int x) -> task<int> { co_return x * 2 + int(shard_id()); }, 20);
    out.back_home = shard_id() == 0;
    out.plain = co_await on_shard(3, [](std::string s) { return int(s.size() + shard_id()); }, std::string("abc"));
    try {
      co_await on_shard(1, []() -> task<int> { throw std::runtime_error("remote"); });
    } catch (const std::runtime_error&) {
      out.threw = true;
    }
    scope s(scope::errors::log);
    s.spawn(remote_sleep_caller(out.cancelled));
    co_await sleep(std::chrono::milliseconds(5));
    s.request_stop();
    co_await s.join();
    co_await sleep(std::chrono::milliseconds(60));  // the remote sleep (50 ms) runs to its end
    post_to_shard(3, []() { ++posted_ran; });
  }
  sums[i] = co_await stress(i, calls);
  co_return sums[i];
}

task<int> bump(shared<int>& counter, int times) {
  for (int k = 0; k < times; ++k) counter.with([](int& v) { ++v; });
  co_return 0;
}

// A member scope that is never joined: only the stop of the runtime can cancel its child.
task<void> sleep_flag(std::chrono::milliseconds d, std::atomic<bool>& seen) {
  if (!co_await stopped_as_optional(sleep(d))) {
    seen = true;
    co_await just_stopped();
  }
}

task<void> member_scope_body(std::size_t i, std::array<std::atomic<bool>, 4>& seen) {
  scope s(scope::errors::log);
  s.spawn(sleep_flag(std::chrono::hours(1), seen[i]));
  if (i == 0) {
    co_await sleep(std::chrono::milliseconds(10));
    shards::current()->stop();
  }
  co_await offload([] { std::this_thread::sleep_for(std::chrono::milliseconds(100)); });  // not cancellable
}

task<void> offload_threads(shared<std::set<std::thread::id>>& ids) {
  for (int k = 0; k < 8; ++k) {
    auto id = co_await offload([] {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      return std::this_thread::get_id();
    });
    ids.with([&](auto& s) { s.insert(id); });
  }
}

}  // namespace

// Each on_shard() round trip with no idle polling: every message wakes a sleeping shard through
// its eventfd (the default 20 us of polling would mask that path).
task<long> ping_sleeping(std::size_t i, int n) {
  if (i != 0) co_return 0;
  long sum = 0;
  for (int k = 0; k < n; ++k) sum += co_await on_shard(1, [](int x) { return x + 1; }, k);
  co_return sum;
}

int main() {
  {  // four shards: each runs f(i) on its own thread with its own shard_id()
    shards s({.threads = 4});
    expect(s.size() == 4, "shards: size");
    seen sn;
    auto r = s.run<std::size_t>([&](std::size_t i) { return report(i, sn); });
    expect(r == 0, "shards: run returns shard 0's result");
    expect(sn.ids == std::set<std::size_t>{0, 1, 2, 3} && sn.ids_match, "shards: shard_id() per shard");
    expect(sn.threads.size() == 4 && sn.threads.contains(std::this_thread::get_id()),
           "shards: one thread each, shard 0 on the caller");
    expect(shard_id() == 0 && shard_count() == 1, "shards: outside run, shard 0 of 1");
  }
  {  // threads = 1: no extra thread
    shards s({.threads = 1});
    auto id = s.run<std::thread::id>([](std::size_t) { return thread_of(); });
    expect(id == std::this_thread::get_id(), "shards: threads = 1 runs on the caller");
  }
  {  // wakes_without_idle_poll
    constexpr int n = 10'000;
    shards s({.threads = 2, .idle_poll = std::chrono::microseconds(0)});
    auto sum = s.run<long>([](std::size_t i) { return ping_sleeping(i, n); });
    expect(sum == long(n) * (n + 1) / 2, std::format("wakes_without_idle_poll: sum {}", sum));
  }
  {  // on_shard: result, exceptions, cancellation, post, stress across 4 shards
    shards s({.threads = 4});
    calls_result out;
    std::array<long, 4> sums{};
    constexpr int calls = 25'000;
    s.run<long>([&](std::size_t i) { return on_shard_suite(i, out, sums, calls); });
    expect(out.doubled == 42 && out.back_home, "on_shard: 20 * 2 + shard 2, resumed on shard 0");
    expect(out.plain == 6, "on_shard: plain function result (3 + shard 3)");
    expect(out.threw, "on_shard: remote exception reaches the caller");
    expect(out.cancelled, "on_shard: cancelled caller gets cancelled");
    expect(remote_finished == 1, "on_shard: the remote call still finished");
    expect(posted_ran == 1, "post_to_shard: ran");
    long want = long(calls) * (calls + 1) / 2;
    expect(std::ranges::all_of(sums, [&](long v) { return v == want; }), "on_shard: stress sums");
  }
  {  // shared<T>: one value, four shards
    shards s({.threads = 4});
    shared<int> counter;
    s.run<int>([&](std::size_t) { return bump(counter, 100'000); });
    expect(counter.get() == 400'000, std::format("shared: 4 x 100000 increments ({})", counter.get()));
    expect(counter.with([](int& v) { return v * 2; }) == 800'000, "shared: with() returns f's result");
  }
  {  // on_shard outside shards / with one shard: direct call
    event_loop loop;
    auto v = loop.run(on_shard(0, [](int x) -> task<int> { co_return x + 1; }, 1));
    expect(v == 2, "on_shard: direct call without shards");
  }
  {  // shard_of spreads consecutive ids evenly
    std::array<int, 4> per{};
    for (std::int64_t id = 1; id <= 100'000; ++id) ++per[shard_of(id, 4)];
    bool even = std::ranges::all_of(per, [](int c) { return std::abs(c - 25'000) < 1'250; });
    expect(even, std::format("shard_of: within 5% ({} {} {} {})", per[0], per[1], per[2], per[3]));
  }
  {  // stop_cancels_member_scopes: shards::stop() reaches tasks of scopes the bodies never join
    shards s({.threads = 4});
    std::array<std::atomic<bool>, 4> seen{};
    s.run<void>([&](std::size_t i) { return member_scope_body(i, seen); });
    expect(std::ranges::all_of(seen, [](auto& b) { return b.load(); }), "stop_cancels_member_scopes: every child cancelled");
  }
  {  // one_blocking_pool: every shard's offload goes to one pool of the configured size
    shards s({.threads = 4, .blocking_threads = 2});
    shared<std::set<std::thread::id>> ids;
    s.run<void>([&](std::size_t) { return offload_threads(ids); });
    auto n = ids.get().size();
    expect(n >= 1 && n <= 2, std::format("one_blocking_pool: {} pool thread(s) for 4 shards (want <= 2)", n));
  }
  return finish();
}
