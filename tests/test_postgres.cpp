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
import cbot.testing;
import cbot.storage.roles;
import cbot.storage.collection;
import cbot.testing.kv;

using namespace cbot;
using storage::sql_value;

// SQL through the facade of a postgres role: typed values, `?` inside quotes, NULL, transactions.
cbot::task<void> sql_suite(storage::database& db) {
  co_await db.exec("DROP TABLE IF EXISTS t");
  co_await db.exec("CREATE TABLE t(a BIGINT, b TEXT, c DOUBLE PRECISION)");
  auto ins = co_await db.exec("INSERT INTO t VALUES(?, ?, ?)", 1, "x ? y", 2.5);
  expect(ins == 1, "insert affected");
  std::vector<sql_value> one{std::int64_t{1}};
  auto r = co_await db.run("SELECT a, b, c FROM t WHERE b = '? literal' OR a = ?", std::move(one));
  expect(r.columns == std::vector<std::string>{"a", "b", "c"}, "columns");
  expect(r.rows.size() == 1 && r.rows[0][0] == sql_value{std::int64_t{1}} && r.rows[0][1] == sql_value{std::string("x ? y")} &&
             r.rows[0][2] == sql_value{2.5},
         "typed row values; ? inside quotes is not a placeholder");
  co_await db.exec("INSERT INTO t VALUES(2, NULL, NULL)");
  auto n = co_await db.run("SELECT b FROM t WHERE a = 2");
  expect(std::holds_alternative<std::monostate>(n.rows.at(0).at(0)), "NULL");
  bool threw = false;
  try {
    co_await db.exec("SELEC 1");
  } catch (const storage_error&) {
    threw = true;
  }
  expect(threw, "syntax error -> storage_error");
  // a LIKE wildcard in a key does not match the prefix
  co_await db.set("u:1", 1);
  co_await db.set("u_x", 2);
  auto u = co_await db.scan<int>("u:");
  expect(u.size() == 1 && u[0].first == "u:1", "kv scan: '_' in a key is no wildcard");
}

int run(const std::string& cmd) { return std::system(cmd.c_str()); }

#ifdef _WIN32
constexpr std::string_view null_dev = "NUL";
constexpr bool own_socket_dir = false;
#else
constexpr std::string_view null_dev = "/dev/null";
constexpr bool own_socket_dir = true;  // the distro's /run/postgresql belongs to the system server
#endif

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
      {  // the facade over a postgres role (pool 1): KV in cbot_kv, transactions over KV and SQL
        std::map<std::string, std::string> roles{{"default", "postgres://postgres@127.0.0.1:54329/postgres"}};
        auto st = loop.run(storage::shard_storage::open(std::move(roles), {}));
        loop.run(check_kv(st->db(), "postgres"));
        loop.run(check_tx(st->db(), "postgres"));
        loop.run(sql_suite(st->db()));
      }
      loop.run(provider_suite(dir));
      {  // ?pool=2 is the engine's, not passed on to libpq
        std::map<std::string, std::string> roles{{"default", "postgres://postgres@127.0.0.1:54329/postgres?pool=2"}};
        auto st = loop.run(storage::shard_storage::open(std::move(roles), {}));
        expect(loop.run(st->db().query<int>("SELECT 7")).at(0) == 7, "postgres://...?pool=2");
      }
    } catch (const std::exception& e) {
      expect(false, std::format("unexpected: {}", e.what()));
    }
    expect_throws<storage_error>(
        [&] {
          std::map<std::string, std::string> roles{{"default", "postgres://x@127.0.0.1:1/x?connect_timeout=2"}};
          (void)loop.run(storage::shard_storage::open(std::move(roles), {}));
        },
        "connection failure -> storage_error");
  }

  run(std::format("pg_ctl -D \"{}\" -m fast -w stop > {} 2>&1", dir, null_dev));
  std::filesystem::remove_all(dir);
  return finish();
}
