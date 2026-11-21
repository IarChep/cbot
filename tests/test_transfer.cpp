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
  return finish();
}
