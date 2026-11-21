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

}  // namespace

int main() {
  {  // shard_safe_crosses_shards
    std::atomic<int> hits{0};
    std::mutex m;
    shards s({.threads = 2});
    auto r = s.run<int>([&](std::size_t i) { return shard_safe_suite(i, hits, m); });
    expect(r == 11 && hits == 1, std::format("shard_safe_crosses_shards: {} (want 11)", r));
  }
  return finish();
}
