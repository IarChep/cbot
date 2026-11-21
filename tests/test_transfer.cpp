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

// ---- task 2: views in arguments are copied for the callee ----

static_assert(shard_argument<std::string_view> && shard_argument<std::span<const int>>, "views are copied");
static_assert(!shard_argument<std::span<int>>, "a mutable span stays an error: the callee could write to it");
static_assert(!shard_argument<int*>, "pointers stay an error");

std::mutex g_seen_m;
std::vector<std::string> g_seen;  // what the delayed callees read

task<void> read_later(std::string_view s) {
  co_await sleep(std::chrono::milliseconds(10));  // the caller's buffer is gone by now
  std::lock_guard lock(g_seen_m);
  g_seen.emplace_back(s);
}

task<std::size_t> size_later(std::string_view s) {
  co_await sleep(std::chrono::milliseconds(5));
  co_return s.size();
}

task<int> views_suite(std::size_t i, std::size_t& size, int& span_sum) {
  if (i != 0) co_return 0;
  {
    std::string local = "hello";
    size = co_await on_shard(1, [](std::string_view s) { return size_later(s); }, std::string_view(local));
  }
  std::vector<int> v{1, 2, 3};
  span_sum = co_await on_shard(1, [](std::span<const int> s) { return s[0] + s[2]; }, std::span<const int>(v));
  for (std::size_t to : {std::size_t(1), std::size_t(0)}) {  // another shard, and this one
    auto buf = std::make_unique<std::string>(std::format("buffer for {}", to));
    post_to_shard(to, [](std::string_view s) { return read_later(s); }, std::string_view(*buf));
    buf.reset();
  }
  for (int k = 0; k < 200; ++k) {
    std::size_t n = 0;
    {
      std::lock_guard lock(g_seen_m);
      n = g_seen.size();
    }
    if (n == 2) break;
    co_await sleep(std::chrono::milliseconds(5));
  }
  co_return 1;
}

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
      out = co_await on_shard(to, [](frozen<cfg> f) { return read_frozen(shard_id(), f); }, f);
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

}  // namespace

int main() {
  {  // shard_safe_crosses_shards
    std::atomic<int> hits{0};
    std::mutex m;
    shards s({.threads = 2});
    auto r = s.run<int>([&](std::size_t i) { return shard_safe_suite(i, hits, m); });
    expect(r == 11 && hits == 1, std::format("shard_safe_crosses_shards: {} (want 11)", r));
  }
  {  // views_are_copied, span_is_copied, view_outlives_caller_buffer (ASan: no report)
    std::size_t size = 0;
    int span_sum = 0;
    shards s({.threads = 2});
    s.run<int>([&](std::size_t i) { return views_suite(i, size, span_sum); });
    std::ranges::sort(g_seen);
    expect(size == 5, std::format("views_are_copied: {} (want 5)", size));
    expect(span_sum == 4, std::format("span_is_copied: {} (want 4)", span_sum));
    expect(g_seen == std::vector<std::string>{"buffer for 0", "buffer for 1"},
           std::format("view_outlives_caller_buffer: {} read(s)", g_seen.size()));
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
  return finish();
}
