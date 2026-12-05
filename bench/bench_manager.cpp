// Plan 4d baselines (task 1), before the manager is built:
//   bench_manager --batch "<storage URL>" [rounds]  K = 1, 8, 32 concurrent single-key reads (pool 1)
//                                                   against one SELECT ... IN (...): us per batch
//   bench_manager --shards [n]                      on_shard round trip, 4 shards: ns per call
//   bench_manager --turn [n]                        an uncontended async_mutex lock + unlock: ns
// Plan 4d task 12, the manager itself (role memory; the entity: an integer key, an int, a short string):
//   bench_manager --manager [n]         mgr_get_hit, entity copy, memory put, mgr_update, mgr_update_behind
//   bench_manager --manager-remote [n]  mgr_get_remote, mgr_update_remote: 4 shards, a key another shard owns
import std;
import cbot.core;
import cbot.storage;
import cbot.storage.collection;
import cbot.storage.database;
import cbot.manager;

struct [[=cbot::entity("bench")]] bench_entity {
  [[=cbot::key]] std::int64_t id = 0;
  int a = 0;
  std::string name;
};
struct [[=cbot::entity("bench_wb"), =cbot::write_behind(std::chrono::seconds(3600))]] bench_behind {
  [[=cbot::key]] std::int64_t id = 0;
  int a = 0;
  std::string name;
};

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

double ns_per(clock_type::time_point a, clock_type::time_point b, long n) { return us_per(a, b, n) * 1000; }

task<void> manager_bench(long n) {
  std::map<std::string, std::string> roles{{"default", "memory"}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  manager<bench_entity> m(*st);
  manager<bench_behind> mb(*st);
  bench_entity e0;
  e0.id = 1;
  e0.name = "Ann";
  (void)co_await m.insert(e0);
  bench_behind b0;
  b0.id = 1;
  b0.name = "Ann";
  (void)co_await mb.insert(b0);
  long sum = 0;
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) {
    auto u = co_await m.get(1);
    sum += u->a + long(u->name.size());
  }
  auto t1 = clock_type::now();
  bench_entity src = e0;
  for (long i = 0; i < n; ++i) {
    src.a = int(i);
    bench_entity c = src;  // what a hit copies out
    sum += c.a + long(c.name.size());
    asm volatile("" : : "r"(&c) : "memory");
  }
  auto t2 = clock_type::now();
  auto* col = co_await st->cols().open<std::int64_t, bench_entity>("bench");
  long u = n / 10;
  for (long i = 0; i < u; ++i) {
    src.a = int(i);
    sum += long(co_await col->put(1, src) & 1);
  }
  auto t3 = clock_type::now();
  for (long i = 0; i < u; ++i) co_await m.update(1, [](bench_entity& x) { ++x.a; });
  auto t4 = clock_type::now();
  for (long i = 0; i < u; ++i) co_await mb.update(1, [](bench_behind& x) { ++x.a; });
  auto t5 = clock_type::now();
  co_await mb.close();
  std::println("mgr_get_hit       {:7.1f} ns  (entity copy {:.1f} ns)", ns_per(t0, t1, n), ns_per(t1, t2, n));
  std::println("mem_put           {:7.1f} ns", ns_per(t2, t3, u));
  std::println("mgr_update        {:7.1f} ns", ns_per(t3, t4, u));
  std::println("mgr_update_behind {:7.1f} ns  (checksum {})", ns_per(t4, t5, u), sum % 7);
}

task<void> manager_remote_bench(manager<bench_entity>& m, std::int64_t key, long n) {
  long sum = 0;
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) {
    auto u = co_await m.get(key);
    sum += u->a;
  }
  auto t1 = clock_type::now();
  for (long i = 0; i < n; ++i) co_await m.update(key, [](bench_entity& x) { ++x.a; });
  auto t2 = clock_type::now();
  std::println("mgr_get_remote    {:7.0f} ns", ns_per(t0, t1, n));
  std::println("mgr_update_remote {:7.0f} ns  (checksum {})", ns_per(t1, t2, n), sum % 7);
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
  } else if (mode == "--manager") {
    event_loop loop;
    loop.run(manager_bench(argc > 2 ? std::atol(argv[2]) : 10'000'000));
  } else if (mode == "--manager-remote") {
    long n = argc > 2 ? std::atol(argv[2]) : 100'000;
    std::atomic<int> opened{0};
    std::atomic<bool> done{false};
    std::int64_t key = 1;
    while (owner_shard(key, 4) == 0) ++key;  // owned by another shard
    shards rt({.threads = 4});
    rt.run<void>([&](std::size_t i) -> task<void> {
      std::map<std::string, std::string> roles{{"default", "memory"}};
      auto st = co_await storage::shard_storage::open(std::move(roles), {});
      manager_set ms(*st);
      auto& m = ms.get<bench_entity>();
      co_await m.open();
      opened.fetch_add(1);
      while (opened.load() < 4) co_await sleep(std::chrono::milliseconds(1));
      if (i == 0) {
        bench_entity e;
        e.id = key;
        e.name = "Ann";
        (void)co_await m.insert(e);
        co_await manager_remote_bench(m, key, n);
        done.store(true);
      } else {
        while (!done.load()) co_await sleep(std::chrono::milliseconds(1));
      }
      co_await ms.close();
    });
  } else {
    long n = argc > 2 ? std::atol(argv[2]) : 10'000'000;
    event_loop loop;
    loop.run(turn_bench(n));
  }
  return 0;
}
