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

}  // namespace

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
  {  // shard_of spreads consecutive ids evenly
    std::array<int, 4> per{};
    for (std::int64_t id = 1; id <= 100'000; ++id) ++per[shard_of(id, 4)];
    bool even = std::ranges::all_of(per, [](int c) { return std::abs(c - 25'000) < 1'250; });
    expect(even, std::format("shard_of: within 5% ({} {} {} {})", per[0], per[1], per[2], per[3]));
  }
  return finish();
}
