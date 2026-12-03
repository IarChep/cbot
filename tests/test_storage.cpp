// Storage over the built-in providers: the memory provider (records in shard partitions, SQL in a
// temporary file), the database facade over "memory" with 4 shards and over sqlite, the sqlite
// provider on the SQL engine.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.database;
import cbot.storage.providers.memory;
import cbot.storage.providers.tiered;
import cbot.storage.roles;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.providers.sqlite;
#endif
import cbot.testing;
import cbot.testing.kv;

using namespace cbot;
using storage::sql_value;
using storage::database;

// ---- the database facade over "memory" with 4 shards: one store, SQL in one temporary file ----

thread_local storage::shard_storage* t_storage = nullptr;  // the calling shard's
database& here() { return t_storage->db(); }

bool fast_since(std::chrono::steady_clock::time_point t0) { return std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1); }

// A write on shard 0 that must not wait: nothing holds the SQL file.
cbot::task<bool> writes_at_once() {
  auto t0 = std::chrono::steady_clock::now();
  co_await here().exec("INSERT INTO t VALUES(9)");
  co_await here().exec("DELETE FROM t WHERE x = 9");
  co_return fast_since(t0);
}

cbot::task<void> memory_facade_suite() {  // on shard 0
  co_await on_shard(1, []() -> cbot::task<void> { co_await here().set("k", std::string("from 1")); });
  auto seen = co_await on_shard(3, []() -> cbot::task<std::optional<std::string>> { co_return co_await here().get<std::string>("k"); });
  expect(seen == "from 1", "memory facade: set on shard 1, get on shard 3");
  auto here_n = co_await here().incr("n");
  auto there_n = co_await on_shard(2, []() -> cbot::task<std::int64_t> { co_return co_await here().incr("n"); });
  expect(here_n == 1 && there_n == 2, "memory facade: KV is the shared memory store");
  for (auto k : {"k", "n"}) co_await here().remove(k);

  co_await on_shard(2, []() -> cbot::task<void> {
    co_await here().exec("CREATE TABLE t(x INTEGER)");
    co_await here().exec("INSERT INTO t VALUES(?)", 1);
  });
  auto n = co_await on_shard(3, []() -> cbot::task<std::int64_t> {
    co_return (co_await here().one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1);
  });
  expect(n == 1, std::format("memory SQL: a row inserted on shard 2 is seen on shard 3 ({})", n));

  bool threw = co_await on_shard(1, []() -> cbot::task<bool> {
    try {
      co_await here().tx([](database& t) -> cbot::task<void> {
        co_await t.exec("INSERT INTO t VALUES(2)");
        throw std::runtime_error("no");
      });
    } catch (const std::runtime_error&) {
      co_return true;
    }
    co_return false;
  });
  auto after = (co_await here().one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1);
  bool free = co_await writes_at_once();
  expect(threw && after == 1 && free, std::format("memory SQL: a failed tx on shard 1 rolls back ({} rows) and frees the file", after));

  co_await on_shard(1, []() -> cbot::task<void> {
    scope s(scope::errors::log);
    s.spawn(here().tx([](database& t) -> cbot::task<void> {
      co_await t.exec("INSERT INTO t VALUES(3)");
      co_await sleep(std::chrono::hours(1));
    }));
    co_await sleep(std::chrono::milliseconds(50));
    s.request_stop();
    co_await s.join();
  });
  co_await sleep(std::chrono::milliseconds(20));  // the ROLLBACK runs in the engine's scope
  after = (co_await here().one<std::int64_t>("SELECT count(*) FROM t")).value_or(-1);
  free = co_await writes_at_once();
  expect(after == 1 && free, std::format("memory SQL: a stopped tx on shard 1 rolls back ({} rows) and frees the file", after));

  co_await check_kv(here(), "memory facade (4 shards)");
}

void memory_facade_tests() {
  shards s({.threads = 4});
  std::atomic<int> opened{0};
  std::atomic<bool> done{false};
  s.run<void>([&](std::size_t i) -> cbot::task<void> {
    std::map<std::string, std::string> roles{{"default", "memory"}};
    auto st = co_await storage::shard_storage::open(std::move(roles), {});
    t_storage = st.get();
    opened.fetch_add(1);
    if (i == 0) {
      while (opened.load() < 4) co_await sleep(std::chrono::milliseconds(1));
      co_await memory_facade_suite();
      done.store(true);
    } else {
      while (!done.load()) co_await sleep(std::chrono::milliseconds(1));  // shard 0 still reaches this shard's partition
    }
    t_storage = nullptr;
  });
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

#ifdef CBOT_WITH_SQLITE
// ---- tiered (plan task 19): a memory cache over sqlite ----
void tiered_tests(cbot::event_loop& loop, const std::filesystem::path& file) {
  using namespace std::chrono_literals;
  auto t = loop.run(storage::open_role("tiered:memory+sqlite::memory:?ttl=1"));
  auto* any = loop.run(t.records({"t19"}));
  loop.run(check_records(*any, "tiered"));

  auto url = "tiered:memory+" + storage::tiered_part("sqlite:" + file.string()) + "?ttl=1";
  auto tr = loop.run(storage::open_role(url));
  auto direct = loop.run(storage::open_role("sqlite:" + file.string()));
  auto* via = loop.run(tr.records({"t19b"}));
  auto* past = loop.run(direct.records({"t19b"}));  // the same table, not through the cache
  (void)loop.run(via->put("k", "a"));
  auto first = loop.run(via->get("k"));
  auto hit = via->get("k");
  expect(hit.await_ready(), "tiered: a hit in the memory cache is ready (no frame)");
  auto second = loop.run(std::move(hit));
  expect(first && first->value == "a" && second && second->version == first->version,
         "tiered: the cache keeps the persistent record's version");
  (void)loop.run(past->put("k", "b"));
  auto stale = loop.run(via->get("k"));
  expect(stale && stale->value == "a", "tiered: a write past the cache is not seen within its ttl (documented)");
  loop.run(sleep(1100ms));
  auto fresh = loop.run(via->get("k"));
  expect(fresh && fresh->value == "b", "tiered: ...and is seen after it");
  (void)loop.run(via->put("k", "c"));
  auto mine = loop.run(via->get("k"));
  expect(mine && mine->value == "c", "tiered: a write through it is seen at once");
  expect(!loop.run(via->replace("k", "x", fresh->version)) && loop.run(via->get("k"))->value == "c",
         "tiered: a refused CAS leaves the current value");
  auto notice = storage::tiered_notice("memory", "sqlite", 1s);
  expect(notice.contains("memory: over sqlite:") && notice.contains("1s"), "tiered: the start warning names the window: " + notice);
  expect_throws<config_error>([&] { (void)loop.run(storage::open_role("tiered:memory+sqlite::memory:?ttl=0")); }, "tiered: ?ttl=0");
  expect_throws<config_error>([&] { (void)loop.run(storage::open_role("tiered:memory")); }, "tiered: one part");
}
#endif

int main() {
  memory_facade_tests();  // before this thread gets its own loop
  memory_provider_tests();
  cbot::event_loop loop;
#ifdef CBOT_WITH_SQLITE
  // one file per test variant: test_storage and its _chaos twins run in parallel
  auto* variant = std::getenv("CBOT_TEST_SHUFFLE");
  auto path = std::filesystem::temp_directory_path() / std::format("cbot_test{}.db", variant ? variant : "");
  auto remove_db = [&] {
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(path.string() + ext);
  };
  remove_db();
  {  // the facade over a sqlite file: KV in cbot_kv, transactions over KV and SQL
    std::map<std::string, std::string> roles{{"default", "sqlite:" + path.string()}};
    auto st = loop.run(storage::shard_storage::open(std::move(roles), {}));
    loop.run(check_kv(st->db(), "sqlite"));
    loop.run(check_tx(st->db(), "sqlite"));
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
  tiered_tests(loop, path);
  {  // spec H.2: the purge loops live in the storage's own scopes and end with it
    long before = live_frames();
    {
      std::map<std::string, std::string> roles{{"default", "sqlite::memory:"}};
      auto st = loop.run(storage::shard_storage::open(std::move(roles), {}));
      loop.run(sleep(std::chrono::milliseconds(1)));  // the purge loop is asleep now
    }
    loop.run(sleep(std::chrono::milliseconds(1)));
    if (before >= 0)
      expect(live_frames() == before, std::format("sqlite: no frame left after the storage ({} left)", live_frames() - before));
  }
  {  // plan 4c journal D1: releasing the connection lease wakes one waiter, not every waiter
    std::map<std::string, std::string> roles{{"default", "sqlite::memory:"}};
    auto st = loop.run(storage::shard_storage::open(std::move(roles), {}));
    auto& db = st->db();
    auto before = loop.resumed();
    loop.run(scope::run([&](scope& s) -> task<> {
      for (int i = 0; i < 1000; ++i) s.spawn([](database& d) -> task<void> { (void)co_await d.get<int>("k"); }(db));
      co_return;
    }));
    auto n = loop.resumed() - before;
    expect(n < 5000, std::format("D1: {} resumptions for 1000 concurrent db.get", n));
  }
  remove_db();
#endif
  return finish();
}
