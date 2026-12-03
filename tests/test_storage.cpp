import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.database;
import cbot.storage.providers.memory;
import cbot.storage.sql_store;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.providers.sqlite;
import cbot.storage.open;
import cbot.storage.providers.shard_sql;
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

#ifdef CBOT_WITH_SQLITE
// ---- "memory" with 4 shards: KV in memory, SQL in SQLite on shard 0, reached from every shard ----

std::optional<storage::database> g_db0;  // shard 0's "memory" database

std::int64_t rows_since(std::chrono::steady_clock::time_point t0, std::int64_t n, bool& fast) {
  fast = std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1);
  return n;
}

cbot::task<void> memory_sql_suite(std::size_t i) {
  if (i != 0) co_return;
  co_await on_shard(2, []() -> cbot::task<void> {
    auto db = storage::shard_view(*g_db0);
    co_await db.exec("CREATE TABLE t(x INTEGER)");
    co_await db.exec("INSERT INTO t VALUES(?)", 1);
  });
  auto n = co_await on_shard(3, []() -> cbot::task<std::int64_t> {
    auto db = storage::shard_view(*g_db0);
    co_return (co_await db.one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1);
  });
  expect(n == 1, std::format("memory SQL: a row inserted on shard 2 is seen on shard 3 ({})", n));

  bool threw = co_await on_shard(1, []() -> cbot::task<bool> {
    auto db = storage::shard_view(*g_db0);
    try {
      co_await db.tx([](storage::database& t) -> cbot::task<void> {
        co_await t.exec("INSERT INTO t VALUES(2)");
        throw std::runtime_error("no");
      });
    } catch (const std::runtime_error&) {
      co_return true;
    }
    co_return false;
  });
  auto t0 = std::chrono::steady_clock::now();
  bool fast = false;
  auto after = rows_since(t0, (co_await g_db0->one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1), fast);
  expect(threw && after == 1 && fast, std::format("memory SQL: a failed tx on shard 1 rolls back ({} rows) and frees the connection", after));

  co_await on_shard(1, []() -> cbot::task<void> {
    auto db = storage::shard_view(*g_db0);
    scope s(scope::errors::log);
    s.spawn(db.tx([](storage::database& t) -> cbot::task<void> {
      co_await t.exec("INSERT INTO t VALUES(3)");
      co_await sleep(std::chrono::hours(1));
    }));
    co_await sleep(std::chrono::milliseconds(50));
    s.request_stop();
    co_await s.join();
  });
  t0 = std::chrono::steady_clock::now();
  after = rows_since(t0, (co_await g_db0->one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1), fast);
  expect(after == 1 && fast, std::format("memory SQL: a cancelled tx on shard 1 rolls back ({} rows) and frees the connection", after));

  // stopped while its BEGIN waits for the connection (shard 0 holds it in a transaction): the
  // rollback overtakes BEGIN and the connection is free afterwards
  scope holder(scope::errors::log);
  holder.spawn(g_db0->tx([](storage::database& t) -> cbot::task<void> {
    co_await t.exec("INSERT INTO t VALUES(4)");
    co_await sleep(std::chrono::milliseconds(100));
    co_await t.exec("DELETE FROM t WHERE x = 4");
  }));
  co_await sleep(std::chrono::milliseconds(5));
  co_await on_shard(1, []() -> cbot::task<void> {
    auto db = storage::shard_view(*g_db0);
    scope s(scope::errors::log);
    s.spawn(db.tx([](storage::database& t) -> cbot::task<void> { co_await t.exec("INSERT INTO t VALUES(5)"); }));
    co_await sleep(std::chrono::milliseconds(20));  // its begin_tx waits on shard 0
    s.request_stop();
    co_await s.join();
  });
  co_await holder.join();
  t0 = std::chrono::steady_clock::now();
  after = rows_since(t0, (co_await g_db0->one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1), fast);
  expect(after == 1 && fast, std::format("memory SQL: stopped during BEGIN, the connection is free after ({} rows)", after));
  auto here = co_await g_db0->incr("k");
  auto there = co_await on_shard(2, []() -> cbot::task<std::int64_t> {
    auto db = storage::shard_view(*g_db0);
    co_return co_await db.incr("k");
  });
  expect(here == 1 && there == 2, "memory SQL: KV is the shared memory store");
}

void memory_sql_tests() {
  shards s({.threads = 4});
  s.run<void>([](std::size_t i) -> cbot::task<void> {
    if (i == 0) g_db0 = co_await storage::open_storage("memory");
    co_await memory_sql_suite(i);
  });
  g_db0.reset();
}
#endif

// A connection that records what ran on it; "wait" holds it until the gate opens.
struct gate_backend final : storage::sql_backend {
  int id;
  event* gate;
  std::vector<std::pair<int, std::string>>* log;
  int* running;
  int* most;
  int* resets;
  task<storage::sql_result> exec(std::string sql, std::vector<sql_value>) override {
    log->emplace_back(id, sql);
    *most = std::max(*most, ++*running);
    if (sql == "wait") co_await gate->wait();
    --*running;
    co_return storage::sql_result{};
  }
  storage::legacy_sql_kind dialect() const noexcept override { return storage::legacy_sql_kind::sqlite; }
  task<void> reset() override {
    ++*resets;
    co_return;
  }
};

// The connection pool of sql_store (plan 4c, task 6).
void pool_tests() {
  event_loop loop;
  event gate;
  std::vector<std::pair<int, std::string>> log;
  int running = 0, most = 0, resets = 0;
  auto make = [&](int n) {
    std::vector<std::unique_ptr<storage::sql_backend>> pool;
    for (int i = 0; i < n; ++i) {
      auto c = std::make_unique<gate_backend>();
      c->id = i, c->gate = &gate, c->log = &log, c->running = &running, c->most = &most, c->resets = &resets;
      pool.push_back(std::move(c));
    }
    return std::make_shared<storage::sql_store>(std::move(pool));
  };
  {  // three connections: three statements at once, the fourth waits for one of them
    auto db = make(3);
    loop.run([&]() -> task<void> {
      co_await scope::run([&](scope& sc) -> task<void> {
        for (int i = 0; i < 4; ++i) sc.spawn([](storage::sql_store& d) -> task<void> { co_await d.query("wait"); }(*db));
        for (int i = 0; i < 5; ++i) co_await yield();
        expect(running == 3 && most == 3, std::format("pool: 3 statements at once with 3 connections ({})", most));
        gate.set();
      });
    }());
    expect(log.size() == 4 && running == 0, "pool: the fourth ran once a connection was free");
  }
  {  // a transaction keeps one connection from BEGIN to COMMIT; another statement uses another one
    gate.reset();
    log.clear();
    auto db = make(2);
    loop.run([&]() -> task<void> {
      co_await scope::run([&](scope& sc) -> task<void> {
        sc.spawn(db->transaction([](storage::sql_database& tx) -> task<void> {
          co_await tx.query("in-tx");
          co_await tx.query("wait");
        }));
        for (int i = 0; i < 5; ++i) co_await yield();
        co_await db->query("outside");
        gate.set();
      });
    }());
    auto on = [&](std::string_view sql) {
      auto it = std::ranges::find_if(log, [&](auto& e) { return e.second == sql; });
      return it == log.end() ? -1 : it->first;
    };
    expect(on("BEGIN") == on("in-tx") && on("BEGIN") == on("COMMIT") && on("outside") != on("BEGIN"),
           "pool: a transaction holds its connection; others use another");
  }
  {  // a statement stopped half-way: that connection is reset before its next statement
    gate.reset();
    resets = 0;
    auto db = make(1);
    loop.run([&]() -> task<void> {
      co_await stopped_as_optional(scope::run([&](scope& sc) -> task<void> {
        sc.spawn([](storage::sql_store& d) -> task<void> { co_await d.query("wait"); }(*db));
        while (running == 0) co_await yield();  // stop it once the statement is in flight
        sc.request_stop();
      }));
      co_await db->query("next");
    }());
    expect(resets == 1, std::format("pool: a stopped statement resets its connection ({} resets)", resets));
    running = 0;
  }
  {  // Review Focus 3: the only connection held by a transaction, c.db() inside it: busy, not a hang
    auto db = make(1);
    db->busy_timeout = std::chrono::milliseconds(50);
    std::string what;
    loop.run(db->transaction([&](storage::sql_database&) -> task<void> {
      try {
        co_await db->query("outer");
      } catch (const storage_error& e) {
        what = e.what();
      }
    }));
    expect(what.contains("busy"), "pool: a statement outside the transaction on a full pool fails busy: " + what);
  }
}

// ---- the memory provider (plan task 9): records in shard partitions, SQL in a temporary file ----

cbot::task<int> memory_provider_shard(std::size_t i, std::vector<std::filesystem::path>& files) {
  auto p = co_await storage::memory_provider::open(storage::parse_url("memory"));
  auto space = co_await p.open_space({"t9"});
  auto any = storage::make_any_records<storage::memory_provider>(space);
  storage::sql_engine<storage::memory_provider> sql(p, 1);
  files[i] = p.sql_file();
  if (i == 0) {  // a private directory: other local users cannot read the bot's data
    auto perms = std::filesystem::status(p.sql_file().parent_path()).permissions();
    expect(p.sql_file().parent_path() != std::filesystem::temp_directory_path() &&
               (perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) == std::filesystem::perms::none,
           "memory provider: the SQL file lives in a directory only the owner can enter");
  }
  if (i == 1) {
    co_await any.put("from1", "1", {}, {.shard_hint = 7});
    co_await sql.query("CREATE TABLE m9(x INTEGER)");
    co_await sql.query("INSERT INTO m9 VALUES(1)");
  }
  co_await cbot::sleep(std::chrono::milliseconds(200));  // shard 1 wrote
  if (i == 3) {
    auto seen = co_await any.get("from1", {.shard_hint = 7});
    expect(seen && seen->value == "1", "memory provider: a record put on shard 1 is read on shard 3");
    auto n = co_await sql.query("SELECT count(*) FROM m9");
    expect(std::get<std::int64_t>(n.rows.at(0).at(0)) == 1, "memory provider: SQL written on shard 1 is read on shard 3");
  }
  if (i == 0) {
    auto mine = space.get("local", {.shard_hint = std::int64_t(0)});  // owner shard_of(0, 4)
    (void)co_await std::move(mine);
    co_await check_records(any, "memory provider (4 shards)");
  }
  co_await cbot::sleep(std::chrono::milliseconds(200));
  co_return 0;
}

void memory_provider_tests() {
  std::vector<std::filesystem::path> files(4);
  {
    shards s({.threads = 4});
    s.run<int>([&](std::size_t i) { return memory_provider_shard(i, files); });
  }
  expect(files[0] == files[3] && !files[0].empty(), "memory provider: every shard has the same SQL file");
  expect(!std::filesystem::exists(files[0]) && !std::filesystem::exists(files[0].parent_path()),
         "memory provider: the SQL file and its directory are gone with the store");
  {  // one loop: a hit is answered without a coroutine frame
    cbot::event_loop loop;
    auto p = loop.run(storage::memory_provider::open(storage::parse_url("memory")));
    auto space = loop.run([](storage::memory_provider& mp) -> task<storage::memory_space> { co_return co_await mp.open_space({"one"}); }(p));
    loop.run([](storage::memory_space& sp) -> task<void> { (void)co_await sp.put("k", "v", {}, {}); }(space));
    auto hit = space.get("k", {});
    expect(hit.await_ready(), "memory provider: a local hit is ready (no frame)");
    loop.run([](storage::op<std::optional<storage::record>> h) -> task<void> {
      auto r = co_await std::move(h);
      expect(r && r->value == "v", "memory provider: the ready value");
    }(std::move(hit)));
    auto any = storage::make_any_records<storage::memory_provider>(space);
    loop.run(check_records(any, "memory provider"));
    auto other = loop.run(storage::memory_provider::open(storage::parse_url("memory")));
    auto other_space = loop.run([](storage::memory_provider& mp) -> task<storage::memory_space> { co_return co_await mp.open_space({"one"}); }(other));
    auto miss = loop.run([](storage::memory_space& sp) -> task<std::optional<storage::record>> { co_return co_await sp.get("k", {}); }(other_space));
    expect(!miss, "memory provider: outside shards every open is its own store");
  }
}

int main() {
  pool_tests();
  sharded_memory_tests();  // before this thread gets its own loop
  memory_provider_tests();
#ifdef CBOT_WITH_SQLITE
  memory_sql_tests();
#endif
  cbot::event_loop loop;
  auto mem = storage::make_memory_kv();
  loop.run(kv_suite(*mem, "memory"));
  loop.run(check_kv(*mem, "memory"));
#ifdef CBOT_WITH_SQLITE
  // one file per test variant: test_storage and its _chaos twins run in parallel
  auto* variant = std::getenv("CBOT_TEST_SHUFFLE");
  auto path = std::filesystem::temp_directory_path() / std::format("cbot_test{}.db", variant ? variant : "");
  auto remove_db = [&] {
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(path.string() + ext);
  };
  remove_db();
  {
    auto db = loop.run(storage::open_sqlite(path));
    loop.run(kv_suite(*db, "sqlite"));
    loop.run(check_kv(*db, "sqlite"));
    loop.run(check_store(*db, "sqlite"));
    expect(db->dialect() == storage::legacy_sql_kind::sqlite, "sqlite: dialect");
    loop.run(sql_suite(*db));
  }
  {  // the sqlite provider on the SQL engine (plan task 6)
    auto p = loop.run(storage::sqlite_provider::open(storage::parse_url("sqlite:" + path.string() + "?pool=3")));
    storage::sql_engine<storage::sqlite_provider> e(std::move(p), 3);
    auto any = storage::make_any_sql(e);
    loop.run(check_sql(any, "sqlite provider"));
    loop.run(check_errors(any, 3, "sqlite provider"));
    auto mp = loop.run(storage::sqlite_provider::open(storage::parse_url("sqlite::memory:")));
    storage::sql_engine<storage::sqlite_provider> me(std::move(mp), 1);
    auto many = storage::make_any_sql(me);
    loop.run(check_sql(many, "sqlite provider :memory:"));
    storage::sql_records<storage::sqlite_provider> recs(e);
    auto rsp = loop.run([](storage::sql_records<storage::sqlite_provider>& r) -> task<storage::sql_records<storage::sqlite_provider>::space> { co_return co_await r.open_space({"cbot_t10"}); }(recs));
    auto anyr = storage::make_any_records<storage::sql_records<storage::sqlite_provider>>(rsp);
    loop.run(check_records(anyr, "sqlite records"));
    auto fp = loop.run(storage::sqlite_provider::open(storage::parse_url("sqlite:" + path.string() + "?sync=full")));
    storage::sql_engine<storage::sqlite_provider> fe(std::move(fp), 1);
    auto sync = loop.run(fe.query("PRAGMA synchronous"));
    expect(std::get<std::int64_t>(sync.rows.at(0).at(0)) == 2, "sqlite provider: ?sync=full");
    auto np = loop.run(storage::sqlite_provider::open(storage::parse_url("sqlite:" + path.string())));
    storage::sql_engine<storage::sqlite_provider> ne(std::move(np), 1);
    expect(std::get<std::int64_t>(loop.run(ne.query("PRAGMA synchronous")).rows.at(0).at(0)) == 1, "sqlite provider: synchronous=NORMAL by default");
    expect_throws<config_error>([&] { (void)loop.run(storage::sqlite_provider::open(storage::parse_url("sqlite::memory:?pool=2"))); },
                                "sqlite provider: :memory: with a pool of 2 is one database per connection");
  }
  {
    auto mem_db = loop.run(storage::open_sqlite(":memory:"));
    loop.run(check_kv(*mem_db, "sqlite :memory:"));
  }
  {  // tx_body_stopped_rolls_back: a stopped body must not leave BEGIN open on the connection
    auto db = loop.run(storage::open_sqlite(":memory:"));
    loop.run(db->query("CREATE TABLE r(x INTEGER)"));
    {
      scope s(scope::errors::log);
      s.spawn(db->transaction([](storage::sql_database& t) -> task<void> {
        co_await t.query("INSERT INTO r VALUES(1)");
        co_await sleep(std::chrono::hours(1));
      }));
      loop.run(sleep(std::chrono::milliseconds(20)));
      s.request_stop();
      loop.run(s.join());
    }
    loop.run(sleep(std::chrono::milliseconds(20)));  // the ROLLBACK runs in the store's scope
    bool committed = false;
    loop.run(db->transaction([&committed](storage::sql_database& t) -> task<void> {  // BEGIN must work
      co_await t.query("INSERT INTO r VALUES(2)");
      committed = true;
    }));
    auto rows = loop.run(db->query("SELECT x FROM r")).rows;
    expect(committed && rows.size() == 1 && std::get<std::int64_t>(rows[0][0]) == 2,
           std::format("tx_body_stopped_rolls_back: {} row(s) left", rows.size()));
  }
  {  // end_tx_runs_while_stopping: shard 0 stopping must still end a transaction a shard began
    auto db = loop.run(storage::open_sqlite(":memory:"));
    loop.run(db->begin_tx(7));
    {
      scope s(scope::errors::log);
      s.request_stop();  // as at shutdown: the task that ends the transaction is spawned stopped
      s.spawn(db->end_tx(7, false));
      loop.run(s.join());
    }
    bool began = false;
    try {
      loop.run(db->begin_tx(8));  // "cannot start a transaction within a transaction" if 7 is open
      began = true;
      loop.run(db->end_tx(8, true));
    } catch (const std::exception& e) {
      std::println(std::cerr, "end_tx_runs_while_stopping: {}", e.what());
    }
    expect(began, "end_tx_runs_while_stopping: the rollback ran and the connection is free");
  }
  {  // spec H.2: the purge loop lives in the store's own scope and ends with the store
    long before = live_frames();
    {
      auto db = loop.run(storage::open_sqlite(":memory:"));
      loop.run(sleep(std::chrono::milliseconds(1)));  // the purge loop is asleep now
    }
    loop.run(sleep(std::chrono::milliseconds(1)));
    if (before >= 0)
      expect(live_frames() == before, std::format("sqlite: no frame left after the store ({} left)", live_frames() - before));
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
