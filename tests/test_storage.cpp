import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.memory;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.sqlite;
#endif
import cbot.testing;
import cbot.testing.kv;

using namespace cbot;
using storage::sql_value;

struct counter {
  int n = 0;
};

cbot::task<void> get_one(storage::kv_store& kv) { co_await kv.get("k"); }

cbot::task<void> kv_suite(storage::kv_store& kv, std::string name) {
  co_await kv.set("a", "1");
  expect(co_await kv.get("a") == "1", name + " kv_basic: get");
  expect(co_await kv.remove("a"), name + " kv_basic: remove existing");
  expect(!(co_await kv.get("a")), name + " kv_basic: gone");
  expect(!(co_await kv.remove("a")), name + " kv_basic: remove missing");

  co_await kv.set("u:1", "{}");
  co_await kv.set("u:2", "{}");
  co_await kv.set("v:1", "{}");
  auto u = co_await kv.scan("u:");
  expect(u.size() == 2 && u[0].first == "u:1" && u[1].first == "u:2", name + " kv_scan");

  storage::database typed(std::shared_ptr<storage::kv_store>(std::shared_ptr<void>(), &kv));
  co_await typed.set("c", counter{3});
  auto c = co_await typed.get<counter>("c");
  expect(c && c->n == 3, name + " kv_typed");
  expect(!(co_await typed.get<counter>("missing")), name + " kv_typed missing");
}

#ifdef CBOT_WITH_SQLITE
cbot::task<void> sql_suite(storage::sql_database& db) {
  co_await db.query("CREATE TABLE t(a INTEGER, b TEXT)");
  auto ins = co_await db.query("INSERT INTO t VALUES(?, ?)", {std::int64_t{1}, std::string("x")});
  expect(ins.affected == 1, "sql insert affected");
  auto r = co_await db.query("SELECT a, b FROM t");
  expect(r.columns == std::vector<std::string>{"a", "b"}, "sql_query: columns");
  expect(r.rows.size() == 1 && r.rows[0] == std::vector<sql_value>{std::int64_t{1}, std::string("x")}, "sql_query: row");

  try {
    co_await db.transaction([](storage::sql_database& tx) -> cbot::task<void> {
      co_await tx.query("INSERT INTO t VALUES(2, 'y')");
      throw std::runtime_error("abort");
    });
    expect(false, "sql_rollback: exception propagates");
  } catch (const std::runtime_error&) {
  }
  auto cnt = co_await db.query("SELECT count(*) FROM t");
  expect(cnt.rows[0][0] == sql_value{std::int64_t{1}}, "sql_rollback: insert undone");

  co_await db.transaction([](storage::sql_database& tx) -> cbot::task<void> {
    co_await tx.query("INSERT INTO t VALUES(3, NULL)");
  });
  auto nul = co_await db.query("SELECT b FROM t WHERE a = 3");
  expect(nul.rows.size() == 1 && std::holds_alternative<std::monostate>(nul.rows[0][0]), "sql commit + NULL");

  bool threw = false;
  try {
    co_await db.query("SELEC 1");
  } catch (const storage_error&) {
    threw = true;
  }
  expect(threw, "sql_error");

  threw = false;
  try {
    co_await db.query("SELECT 1; DELETE FROM t");
  } catch (const storage_error&) {
    threw = true;
  }
  expect(threw, "multiple statements rejected");
}
#endif

// ---- sharded memory (4 shards): one store, a partition per shard ----

storage::kv_store* g_kv = nullptr;  // created on shard 0, used by every shard

cbot::task<int> sharded_memory_suite(std::size_t i) {
  if (i != 0) co_return 0;
  co_await on_shard(1, []() -> cbot::task<void> { co_await g_kv->set("k", "from 1"); });
  auto seen = co_await on_shard(3, []() -> cbot::task<std::optional<std::string>> { return g_kv->get("k"); });
  expect(seen == "from 1", "sharded memory: set on shard 1, get on shard 3");

  auto before = storage::memory_partition_ops(*g_kv);
  co_await g_kv->set("hinted", "1", {}, {.shard_hint = 7});
  expect(co_await g_kv->get("hinted", {.shard_hint = 7}) == "1", "sharded memory: hinted key reads back");
  auto after = storage::memory_partition_ops(*g_kv);
  auto owner = shard_of(7, 4);
  bool only_owner = true;
  for (std::size_t s = 0; s < 4; ++s) only_owner = only_owner && after[s] - before[s] == (s == owner ? 2u : 0u);
  expect(only_owner, std::format("sharded memory: hint 7 runs on shard {}", owner));

  co_await kv_suite(*g_kv, "sharded memory");
  co_await check_kv(*g_kv, "sharded memory");
  co_return 0;
}

void sharded_memory_tests() {
  shards s({.threads = 4});
  std::unique_ptr<storage::kv_store> kv;
  s.run<int>([&](std::size_t i) {
    if (i == 0) {
      kv = storage::make_memory_kv();  // on a shard: one partition per shard
      g_kv = kv.get();
    }
    return sharded_memory_suite(i);
  });
  g_kv = nullptr;
}

int main() {
  sharded_memory_tests();  // before this thread gets its own loop
  cbot::event_loop loop;
  auto mem = storage::make_memory_kv();
  loop.run(kv_suite(*mem, "memory"));
  loop.run(check_kv(*mem, "memory"));
#ifdef CBOT_WITH_SQLITE
  auto path = std::filesystem::temp_directory_path() / "cbot_test.db";
  auto remove_db = [&] {
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(path.string() + ext);
  };
  remove_db();
  {
    auto db = loop.run(storage::open_sqlite(path));
    loop.run(kv_suite(*db, "sqlite"));
    loop.run(check_kv(*db, "sqlite"));
    loop.run(check_store(*db, "sqlite"));
    loop.run(sql_suite(*db));
  }
  {
    auto mem_db = loop.run(storage::open_sqlite(":memory:"));
    loop.run(check_kv(*mem_db, "sqlite :memory:"));
  }
  {  // plan journal D1: releasing the connection lease wakes one waiter, not every waiter
    auto db = loop.run(storage::open_sqlite(":memory:"));
    auto before = loop.resumed();
    loop.run(scope::run([&](scope& s) -> task<> {
      for (int i = 0; i < 1000; ++i) s.spawn(get_one(*db));
      co_return;
    }));
    auto n = loop.resumed() - before;
    expect(n < 5000, std::format("D1: {} resumptions for 1000 concurrent kv.get", n));
  }
  // a phase-2 file keeps KV in table `kv` (no expires_at): renamed and upgraded on open
  remove_db();
  {
    auto db = loop.run(storage::open_sqlite(path));
    loop.run(db->query("DROP TABLE cbot_kv"));
    loop.run(db->query("CREATE TABLE kv(key TEXT PRIMARY KEY, value TEXT NOT NULL)"));
    loop.run(db->query("INSERT INTO kv VALUES('old', '7')"));
  }
  {
    auto db = loop.run(storage::open_sqlite(path));
    expect(loop.run(db->get("old")) == "7", "sqlite: old kv table migrated");
    loop.run(db->set("new", "1", std::chrono::seconds(60)));
    expect(loop.run(db->get("new")) == "1", "sqlite: migrated table has expires_at");
  }
  remove_db();
#endif
  return finish();
}
