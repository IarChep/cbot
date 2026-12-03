// Integration test against a throwaway local PostgreSQL cluster (initdb + pg_ctl on port 54329).
// Skips (passes) when the server tools are not installed.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.database;
import cbot.storage.providers.postgres;
import cbot.storage.open;
import cbot.testing;
import cbot.storage.roles;
import cbot.storage.collection;
import cbot.testing.kv;

using namespace cbot;
using storage::sql_value;

struct counter {
  int n = 0;
};

cbot::task<void> kv_suite(storage::kv_store& kv) {
  co_await kv.set("a", "1");
  expect(co_await kv.get("a") == "1", "kv get");
  co_await kv.set("a", "2");
  expect(co_await kv.get("a") == "2", "kv overwrite");
  expect(co_await kv.remove("a"), "kv remove existing");
  expect(!(co_await kv.remove("a")), "kv remove missing");
  co_await kv.set("u:2", "{}");
  co_await kv.set("u:1", "{}");
  co_await kv.set("u_x", "{}");  // LIKE wildcards in keys must not match the prefix "u:"
  auto u = co_await kv.scan("u:");
  expect(u.size() == 2 && u[0].first == "u:1" && u[1].first == "u:2", "kv scan prefix, sorted");
  storage::database typed(std::shared_ptr<storage::kv_store>(std::shared_ptr<void>(), &kv));
  co_await typed.set("c", counter{3});
  expect((co_await typed.get<counter>("c"))->n == 3, "kv typed");
}

cbot::task<void> sql_suite(storage::sql_database& db) {
  co_await db.query("DROP TABLE IF EXISTS t");
  co_await db.query("CREATE TABLE t(a BIGINT, b TEXT, c DOUBLE PRECISION)");
  auto ins = co_await db.query("INSERT INTO t VALUES(?, ?, ?)", {std::int64_t{1}, std::string("x ? y"), 2.5});
  expect(ins.affected == 1, "insert affected");
  auto r = co_await db.query("SELECT a, b, c FROM t WHERE b = '? literal' OR a = ?", {std::int64_t{1}});
  expect(r.columns == std::vector<std::string>{"a", "b", "c"}, "columns");
  expect(r.rows.size() == 1 && r.rows[0][0] == sql_value{std::int64_t{1}} && r.rows[0][1] == sql_value{std::string("x ? y")} &&
             r.rows[0][2] == sql_value{2.5},
         "typed row values; ? inside quotes is not a placeholder");
  co_await db.query("INSERT INTO t VALUES(2, NULL, NULL)");
  auto n = co_await db.query("SELECT b FROM t WHERE a = 2");
  expect(std::holds_alternative<std::monostate>(n.rows[0][0]), "NULL");

  try {
    co_await db.transaction([](storage::sql_database& tx) -> cbot::task<void> {
      co_await tx.query("INSERT INTO t VALUES(3, 'z', 0)");
      throw std::runtime_error("abort");
    });
  } catch (const std::runtime_error&) {
  }
  auto cnt = co_await db.query("SELECT count(*) FROM t");
  expect(cnt.rows[0][0] == sql_value{std::int64_t{2}}, "rollback");

  co_await db.transaction([](storage::sql_database& tx) -> cbot::task<void> {
    co_await tx.query("INSERT INTO t VALUES(4, 'w', 1)");
  });
  cnt = co_await db.query("SELECT count(*) FROM t");
  expect(cnt.rows[0][0] == sql_value{std::int64_t{3}}, "commit");

  bool threw = false;
  try {
    co_await db.query("SELEC 1");
  } catch (const storage_error&) {
    threw = true;
  }
  expect(threw, "syntax error -> storage_error");
}

int run(const std::string& cmd) { return std::system(cmd.c_str()); }

#ifdef _WIN32
constexpr std::string_view null_dev = "NUL";
constexpr bool own_socket_dir = false;
#else
constexpr std::string_view null_dev = "/dev/null";
constexpr bool own_socket_dir = true;  // the distro's /run/postgresql belongs to the system server
#endif

// Native driver (plan 4c, task 7): a pool, pipeline mode, a server restart, a stopped statement.
cbot::task<void> native_suite(std::string conninfo, std::string dir) {
  using namespace std::chrono_literals;
  auto db = co_await storage::open_postgres(conninfo, 4);
  {  // four connections: four pg_sleep(0.2) at once take ~0.2 s, not 0.8
    auto t0 = cbot::now();
    std::vector<task<storage::sql_result>> four;
    for (int i = 0; i < 4; ++i) four.push_back(db->query("SELECT pg_sleep(0.2)"));
    co_await cbot::when_all(std::move(four));
    auto took = cbot::now() - t0;
    expect(took < 500ms, std::format("pool=4: 4 statements in parallel ({} ms)",
                                     std::chrono::duration_cast<std::chrono::milliseconds>(took).count()));
  }
  {  // a pipeline of 100: one result per statement
    co_await db->query("DROP TABLE IF EXISTS pl");
    co_await db->query("CREATE TABLE pl(a BIGINT)");
    std::vector<storage::sql_statement> st;
    for (int i = 0; i < 100; ++i) st.push_back({"INSERT INTO pl VALUES(?)", {std::int64_t{i}}});
    auto r = co_await db->pipeline(std::move(st));
    auto cnt = co_await db->query("SELECT count(*) FROM pl");
    expect(r.size() == 100 && cnt.rows[0][0] == sql_value{std::int64_t{100}}, "pipeline: 100 statements, 100 results");
  }
  {  // Review Focus 2: a statement stopped half-way; the next one on the pool works
    co_await stopped_as_optional(scope::run([&](scope& sc) -> task<void> {
      for (int i = 0; i < 4; ++i)
        sc.spawn([](storage::sql_store& d) -> task<void> { co_await d.query("SELECT pg_sleep(5)"); }(*db));
      co_await cbot::sleep(100ms);
      sc.request_stop();
    }));
    auto t0 = cbot::now();
    auto one = co_await db->query("SELECT 1");
    expect(one.rows.size() == 1 && cbot::now() - t0 < 2s, "a stopped statement: the next one runs at once");
  }
  {  // Review Focus 1: the server restarts; a statement fails once, then the connection comes back
    run(std::format("pg_ctl -D \"{}\" -m fast -w restart > {} 2>&1", dir, null_dev));
    int failed = 0;
    for (int i = 0; i < 4; ++i) {  // every connection of the pool saw the restart
      try {
        co_await db->query("SELECT 1");
      } catch (const storage_error&) {
        ++failed;
      }
    }
    auto ok = co_await db->query("SELECT 2");
    expect(ok.rows.size() == 1 && failed <= 4, std::format("restart: {} failed, then it works", failed));
  }
}

struct pg_row {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  std::optional<double> score;
};

// The postgres provider on the SQL engine (plan task 7).
cbot::task<void> provider_suite(std::string dir) {
  using namespace std::chrono_literals;
  auto p = co_await storage::postgres_provider::open(storage::parse_url("postgres://postgres@127.0.0.1:54329/postgres"));
  storage::sql_engine<storage::postgres_provider> e(std::move(p), 4);
  auto any = storage::make_any_sql(e);
  co_await check_sql(any, "postgres provider");
  co_await check_errors(any, 4, "postgres provider");
  storage::sql_records<storage::postgres_provider> recs(e);
  auto rsp = co_await recs.open_space({"cbot_t10"});
  auto anyr = storage::make_any_records<storage::sql_records<storage::postgres_provider>>(rsp);
  co_await check_records(anyr, "postgres records");
  {  // schema from types (plan task 16)
    auto role = co_await storage::open_role("postgres://postgres@127.0.0.1:54329/postgres");
    co_await check_schema(role, "postgres");
    auto ddl = storage::schema_sql<pg_row>(storage::postgres_provider::dialect, "cbot_ddl");
    expect(ddl == "CREATE TABLE IF NOT EXISTS \"cbot_ddl\"(\"id\" BIGINT PRIMARY KEY, \"name\" TEXT NOT NULL, \"score\" DOUBLE "
                  "PRECISION, \"expires_at\" BIGINT, \"version\" BIGINT NOT NULL)",
           "schema_sql: postgres DDL " + ddl);
    co_await any.query("DROP TABLE IF EXISTS cbot_ddl");
    co_await any.query(std::move(ddl));
    auto cols = co_await any.query("SELECT COUNT(*) FROM information_schema.columns WHERE table_name = 'cbot_ddl'");
    expect(cols.rows.size() == 1 && cols.rows[0][0] == sql_value{std::int64_t{5}}, "schema_sql: postgres runs it");
  }
  {  // a pool of 4: four statements at once
    auto t0 = cbot::now();
    co_await scope::run([&](scope& sc) -> task<void> {
      for (int i = 0; i < 4; ++i) sc.spawn([](storage::any_sql& d) -> task<void> { co_await d.query("SELECT pg_sleep(0.2)"); }(any));
      co_return;
    });
    expect(cbot::now() - t0 < 500ms, "postgres provider: 4 x pg_sleep(0.2) at once on a pool of 4");
  }
  {  // the atomic batch goes through pipeline mode: 100 statements, 100 results
    co_await any.query("DROP TABLE IF EXISTS pl2");
    co_await any.query("CREATE TABLE pl2(a BIGINT PRIMARY KEY)");
    std::vector<storage::sql_statement> st;
    for (int i = 0; i < 100; ++i) st.push_back({"INSERT INTO pl2 VALUES(?)", {std::int64_t{i}}});
    auto r = co_await any.pipeline(std::move(st));
    auto cnt = co_await any.query("SELECT count(*) FROM pl2");
    expect(r.size() == 100 && cnt.rows[0][0] == sql_value{std::int64_t{100}}, "postgres provider: pipeline of 100");
  }
  {  // a statement stopped half-way: the next one runs at once
    co_await stopped_as_optional(scope::run([&](scope& sc) -> task<void> {
      for (int i = 0; i < 4; ++i) sc.spawn([](storage::any_sql& d) -> task<void> { co_await d.query("SELECT pg_sleep(5)"); }(any));
      co_await cbot::sleep(100ms);
      sc.request_stop();
    }));
    auto t0 = cbot::now();
    auto one = co_await any.query("SELECT 1");
    expect(one.rows.size() == 1 && cbot::now() - t0 < 2s, "postgres provider: a stopped statement, the next runs at once");
  }
  {  // Review Focus 1: a restart while a statement is in flight -> unknown_outcome, not retried; then it works
    storage_errc code = storage_errc::other;
    co_await scope::run([&](scope& sc) -> task<void> {
      sc.spawn([](storage::any_sql& d, storage_errc& c) -> task<void> {
        try {
          co_await d.query("SELECT pg_sleep(3)");
        } catch (const storage_error& x) {
          c = x.code();
        }
      }(any, code));
      co_await cbot::sleep(200ms);
      run(std::format("pg_ctl -D \"{}\" -m fast -w restart > {} 2>&1", dir, null_dev));
    });
    expect(code == storage_errc::unknown_outcome, std::format("postgres provider: in flight at a restart -> unknown_outcome ({})", int(code)));
    int failed = 0;
    for (int i = 0; i < 4; ++i) {  // idle connections the server closed are found before sending: retried
      try {
        co_await any.query("SELECT 1");
      } catch (const storage_error&) {
        ++failed;
      }
    }
    expect(failed == 0, std::format("postgres provider: after a restart every statement works ({} failed)", failed));
  }
}

int main() {
  if (run(std::format("initdb --version > {} 2>&1", null_dev)) != 0) {
    std::println("initdb not found: skipping");
    return 0;
  }
  auto dir = (std::filesystem::temp_directory_path() / "cbot_pg_test").string();
  std::filesystem::remove_all(dir);
  auto log = dir + ".log";
  expect(run(std::format("initdb -D \"{}\" -U postgres --auth=trust -E UTF8 > \"{}\" 2>&1", dir, log)) == 0, "initdb");
  auto socket_opt = own_socket_dir ? std::format(" -k {}", dir) : std::string();
  expect(run(std::format("pg_ctl -D \"{}\" -o \"-p 54329 -c listen_addresses=127.0.0.1{}\" -l \"{}\" -w start > {} 2>&1",
                         dir, socket_opt, log, null_dev)) == 0,
         "pg_ctl start");

  {
    cbot::event_loop loop;
    try {
      auto db = loop.run(storage::open_postgres("host=127.0.0.1 port=54329 user=postgres dbname=postgres"));
      loop.run(db->query("DROP TABLE IF EXISTS cbot_kv"));  // the cluster is reused between runs
      db = loop.run(storage::open_postgres("host=127.0.0.1 port=54329 user=postgres dbname=postgres"));
      loop.run(kv_suite(*db));
      loop.run(check_kv(*db, "postgres"));
      loop.run(check_store(*db, "postgres"));
      expect(db->dialect() == storage::legacy_sql_kind::postgres, "postgres: dialect");
      loop.run(sql_suite(*db));
      loop.run(native_suite("host=127.0.0.1 port=54329 user=postgres dbname=postgres", dir));
      loop.run(provider_suite(dir));
      // the registry: postgres:// URL with ?pool (not passed on to libpq)
      auto viaurl = loop.run(storage::open_storage("postgres://postgres@127.0.0.1:54329/postgres?pool=2"));
      expect(loop.run(viaurl.query<int>("SELECT 7")).at(0) == 7, "open_storage(postgres://...?pool=2)");
    } catch (const std::exception& e) {
      expect(false, std::format("unexpected: {}", e.what()));
    }
    expect_throws<storage_error>([&] { loop.run(storage::open_postgres("host=127.0.0.1 port=1 user=x connect_timeout=2")); },
                                 "connection failure -> storage_error");
  }

  run(std::format("pg_ctl -D \"{}\" -m fast -w stop > {} 2>&1", dir, null_dev));
  std::filesystem::remove_all(dir);
  return finish();
}
