// Integration test against a throwaway local MariaDB server (mariadb-install-db + mariadbd on port
// 33069, lib/tools/probes/phase4c/README.md). Skips (passes) when the server is not installed.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.providers.mysql;
import cbot.testing;
import cbot.storage.roles;
import cbot.testing.kv;

using namespace cbot;
using namespace std::chrono_literals;
using storage::sql_value;

namespace {

int run(const std::string& cmd) { return std::system(cmd.c_str()); }

struct server {
  std::string dir;
  bool start() {
    run(std::format("mariadbd --no-defaults --datadir={0}/data --port=33069 --bind-address=127.0.0.1 --socket={0}/sock "
                    "--pid-file={0}/pid --skip-grant-tables --log-error={0}/err.log > /dev/null 2>&1 &",
                    dir));
    for (int i = 0; i < 200; ++i) {  // ready when it answers
      if (run(std::format("mariadb-admin --no-defaults -S {}/sock -u root ping > /dev/null 2>&1", dir)) == 0) return true;
      std::this_thread::sleep_for(50ms);
    }
    return false;
  }
  void stop() {
    run(std::format("mariadb-admin --no-defaults -S {}/sock -u root shutdown > /dev/null 2>&1", dir));
    for (int i = 0; i < 200 && std::filesystem::exists(dir + "/sock"); ++i) std::this_thread::sleep_for(50ms);
  }
};

task<void> suite(server& srv) {
  auto p = co_await storage::mysql_provider::open(storage::parse_url("mysql://root@127.0.0.1:33069/cbot_test"));
  storage::sql_engine<storage::mysql_provider> e(std::move(p), 4);
  auto any = storage::make_any_sql(e);
  co_await check_sql(any, "mysql");
  co_await check_errors(any, 4, "mysql");
  storage::sql_records<storage::mysql_provider> recs(e);
  auto rsp = co_await recs.open_space({"cbot_t10"});
  auto anyr = storage::make_any_records<storage::sql_records<storage::mysql_provider>>(rsp);
  co_await check_records(anyr, "mysql records");
  {  // schema from types (plan task 16)
    auto role = co_await storage::open_role("mysql://root@127.0.0.1:33069/cbot_test");
    co_await check_schema(role, "mysql");
  }
  {  // `?` inside a string literal is not a parameter; typed values back
    auto r = co_await any.query("SELECT 'x?y' AS a, ? AS b, 2.5 AS c, NULL AS d", {std::int64_t{7}});
    expect(r.rows.size() == 1 && r.rows[0][0] == sql_value{std::string("x?y")} && r.rows[0][1] == sql_value{std::int64_t{7}} &&
               std::holds_alternative<double>(r.rows[0][2]) && std::holds_alternative<std::monostate>(r.rows[0][3]),
           "mysql: literal ?, typed values, NULL");
  }
  {  // ssl=1 against a server without TLS: no connection (fail closed), not a silent plaintext one
    auto sp = co_await storage::mysql_provider::open(storage::parse_url("mysql://root@localhost:33069/cbot_test?ssl=1"));
    storage::sql_engine<storage::mysql_provider> se(std::move(sp), 1);
    storage_errc code = storage_errc::other;
    try {
      co_await se.query("SELECT 1");
    } catch (const storage_error& x) {
      code = x.code();
    }
    expect(code == storage_errc::unavailable, "mysql: ssl=1 to a plaintext server fails closed");
    bool cfg = false;
    try {
      (void)co_await storage::mysql_provider::open(storage::parse_url("mysql://h/db?ssl_ca=/x"));
    } catch (const config_error&) {
      cfg = true;
    }
    expect(cfg, "mysql: ssl_ca without ssl=1 is a config error");
  }
  {  // a pool of 4: four statements at once
    auto t0 = cbot::now();
    co_await scope::run([&](scope& sc) -> task<void> {
      for (int i = 0; i < 4; ++i) sc.spawn([](storage::any_sql& d) -> task<void> { co_await d.query("SELECT SLEEP(0.2)"); }(any));
      co_return;
    });
    expect(cbot::now() - t0 < 500ms, "mysql: 4 x SLEEP(0.2) at once on a pool of 4");
  }
  {  // Review Focus 1: the server restarts while a statement is in flight
    storage_errc code = storage_errc::other;
    co_await scope::run([&](scope& sc) -> task<void> {
      sc.spawn([](storage::any_sql& d, storage_errc& c) -> task<void> {
        try {
          co_await d.query("SELECT SLEEP(3)");
        } catch (const storage_error& x) {
          c = x.code();
        }
      }(any, code));
      co_await cbot::sleep(200ms);
      srv.stop();
      expect(srv.start(), "mysql: server back");
    });
    expect(code == storage_errc::unknown_outcome, std::format("mysql: in flight at a restart -> unknown_outcome ({})", int(code)));
    int failed = 0;
    for (int i = 0; i < 4; ++i) {
      try {
        co_await any.query("SELECT 1");
      } catch (const storage_error&) {
        ++failed;
      }
    }
    expect(failed == 0, std::format("mysql: after a restart every statement works ({} failed)", failed));
  }
}

}  // namespace

int main() {
  if (run("mariadbd --version > /dev/null 2>&1") != 0) {
    std::println("mariadbd not found: skipping");
    return 0;
  }
  server srv{(std::filesystem::temp_directory_path() / "cbot_my_test").string()};
  srv.stop();  // a server left by an earlier run
  std::filesystem::remove_all(srv.dir);
  std::filesystem::create_directories(srv.dir);
  expect(run(std::format("mariadb-install-db --no-defaults --datadir={}/data --auth-root-authentication-method=normal "
                         "--skip-test-db > {}/install.log 2>&1",
                         srv.dir, srv.dir)) == 0,
         "mariadb-install-db");
  expect(srv.start(), "mariadbd starts");
  run(std::format("mariadb --no-defaults -S {}/sock -u root -e 'CREATE DATABASE cbot_test' > /dev/null 2>&1", srv.dir));
  {
    event_loop loop;
    try {
      loop.run(suite(srv));
    } catch (const std::exception& e) {
      expect(false, std::format("unexpected: {}", e.what()));
    }
  }
  srv.stop();
  std::filesystem::remove_all(srv.dir);
  return finish();
}
