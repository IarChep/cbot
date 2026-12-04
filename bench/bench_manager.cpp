// Plan 4d baselines (task 1), before the manager is built:
//   bench_manager --batch "<storage URL>" [rounds]  K = 1, 8, 32 concurrent single-key reads (pool 1)
//                                                   against one SELECT ... IN (...): us per batch
//   bench_manager --shards [n]                      on_shard round trip, 4 shards: ns per call
//   bench_manager --turn [n]                        an uncontended async_mutex lock + unlock: ns
import std;
import cbot.core;
import cbot.storage;
import cbot.storage.database;

using namespace cbot;
using clock_type = std::chrono::steady_clock;

namespace {

double us_per(clock_type::time_point a, clock_type::time_point b, long n) {
  return std::chrono::duration<double, std::micro>(b - a).count() / double(n);
}

task<std::optional<std::string>> read_one(storage::database& db, std::int64_t id) {
  co_return co_await db.one<std::string>("SELECT v FROM cbot_b WHERE id = ?", id);
}

task<void> batch_bench(std::string url, long rounds) {
  std::map<std::string, std::string> roles{{"default", url}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  auto& db = st->db();
  (void)co_await db.exec("DROP TABLE IF EXISTS cbot_b");
  (void)co_await db.exec("CREATE TABLE cbot_b(id BIGINT PRIMARY KEY, v TEXT)");
  for (std::int64_t i = 0; i < 1000; ++i) (void)co_await db.exec("INSERT INTO cbot_b(id, v) VALUES(?, ?)", i, std::format("value {}", i));
  for (int k : {1, 8, 32}) {
    auto t0 = clock_type::now();
    for (long r = 0; r < rounds; ++r) {
      std::vector<task<std::optional<std::string>>> reads;
      for (int j = 0; j < k; ++j) reads.push_back(read_one(db, (r * 37 + j * 13) % 1000));
      (void)co_await when_all(std::move(reads));
    }
    auto t1 = clock_type::now();
    for (long r = 0; r < rounds; ++r) {
      std::string sql = "SELECT id, v FROM cbot_b WHERE id IN (";
      std::vector<storage::sql_value> params;
      for (int j = 0; j < k; ++j) {
        sql += j ? ", ?" : "?";
        params.emplace_back(std::int64_t((r * 37 + j * 13) % 1000));
      }
      sql += ")";
      (void)co_await db.run(std::move(sql), std::move(params));
    }
    auto t2 = clock_type::now();
    std::println("K={:2}: {} single reads {:8.1f} us, one IN {:8.1f} us  (x{:.1f})", k, k, us_per(t0, t1, rounds),
                 us_per(t1, t2, rounds), us_per(t0, t1, rounds) / us_per(t1, t2, rounds));
  }
  (void)co_await db.exec("DROP TABLE cbot_b");
}

struct small_entity {
  int a = 0, b = 0;
  std::string name;
};

std::int64_t echo_int(std::int64_t v) { return v + 1; }
small_entity echo_entity(small_entity e) {
  ++e.a;
  return e;
}

task<void> shard_bench(long n) {
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) (void)co_await on_shard(1, [](std::int64_t v) { return echo_int(v); }, std::int64_t(i));
  auto t1 = clock_type::now();
  for (long i = 0; i < n; ++i) {
    small_entity e{int(i), 2, "Ann"};
    (void)co_await on_shard(1, [](small_entity x) { return echo_entity(std::move(x)); }, std::move(e));
  }
  auto t2 = clock_type::now();
  std::println("on_shard round trip, 4 shards: int64 {:.0f} ns, entity {:.0f} ns", us_per(t0, t1, n) * 1000,
               us_per(t1, t2, n) * 1000);
}

task<void> turn_bench(long n) {
  async_mutex m;
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) {
    co_await m.lock();
    m.unlock();
  }
  auto t1 = clock_type::now();
  std::println("async_mutex lock + unlock, uncontended: {:.1f} ns", us_per(t0, t1, n) * 1000);
}

}  // namespace

int main(int argc, char** argv) {
  std::string_view mode = argc > 1 ? argv[1] : "--turn";
  if (mode == "--batch" && argc > 2) {
    event_loop loop;
    loop.run(batch_bench(argv[2], argc > 3 ? std::atol(argv[3]) : 200));
  } else if (mode == "--shards") {
    long n = argc > 2 ? std::atol(argv[2]) : 200'000;
    std::atomic<bool> done{false};
    shards rt({.threads = 4});
    rt.run<void>([&](std::size_t i) -> task<void> {
      if (i == 0) {
        co_await shard_bench(n);
        done.store(true);
      } else {
        while (!done.load()) co_await sleep(std::chrono::milliseconds(1));
      }
    });
  } else {
    long n = argc > 2 ? std::atol(argv[2]) : 10'000'000;
    event_loop loop;
    loop.run(turn_bench(n));
  }
  return 0;
}
