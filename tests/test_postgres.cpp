// Integration test against a throwaway local PostgreSQL cluster (initdb + pg_ctl on port 54329).
// Skips (passes) when the server tools are not installed.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.postgres;
import cbot.testing;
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
      expect(db->dialect() == storage::sql_dialect::postgres, "postgres: dialect");
      loop.run(sql_suite(*db));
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
