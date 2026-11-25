// The storage core: op<R>, error classes, the facet concepts a provider satisfies, URLs.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
namespace st = cbot::storage;

namespace {

// ---- facet fakes: the smallest types that satisfy (or miss) the concepts ----

struct fake_conn {
  st::op<st::sql_result> exec(st::statement_ref, std::span<const st::sql_value>) { return st::sql_result{}; }
  st::op<void> reset() { return {}; }
};
struct no_reset_conn {
  st::op<st::sql_result> exec(st::statement_ref, std::span<const st::sql_value>) { return st::sql_result{}; }
};

struct fake_sql {
  static constexpr st::sql_dialect dialect{.name = "fake"};
  using connection = fake_conn;
  st::op<fake_conn> connect() { return fake_conn{}; }
  static task<fake_sql> open(const st::url&) { co_return fake_sql{}; }
};

struct fake_space {
  st::op<std::optional<st::record>> get(std::string, st::record_opts) { return std::optional<st::record>{}; }
  st::op<std::uint64_t> put(std::string, std::string, std::chrono::milliseconds, st::record_opts) { return std::uint64_t{1}; }
  st::op<bool> create(std::string, std::string, std::chrono::milliseconds, st::record_opts) { return true; }
  st::op<bool> replace(std::string, std::string, std::uint64_t, std::chrono::milliseconds, st::record_opts) { return true; }
  st::op<bool> remove(std::string, std::optional<std::uint64_t>, st::record_opts) { return true; }
  st::op<std::int64_t> add(std::string, std::int64_t, st::record_opts) { return std::int64_t{1}; }
  st::op<std::vector<std::pair<std::string, st::record>>> scan(std::string, st::record_opts) {
    return std::vector<std::pair<std::string, st::record>>{};
  }
};
struct fake_records {
  using space = fake_space;
  static constexpr st::capabilities caps{.ttl = true, .cas = true};
  st::op<fake_space> open_space(st::space_spec) { return fake_space{}; }
  static task<fake_records> open(const st::url&) { co_return fake_records{}; }
};

static_assert(st::sql_connection<fake_conn>);
static_assert(!st::sql_connection<no_reset_conn>);
static_assert(st::sql_provider<fake_sql>);
static_assert(!st::sql_provider<fake_records>);
static_assert(st::records_space<fake_space>);
static_assert(st::records_provider<fake_records>);
static_assert(!st::records_provider<fake_sql>);
static_assert(st::storage_provider_type<fake_sql> && st::storage_provider_type<fake_records>);
static_assert(!st::storage_provider_type<fake_conn>);

// ---- op<R> ----

task<int> late(int v) {
  co_await sleep(1ms);
  co_return v;
}
task<int> late_throw() {
  co_await sleep(1ms);
  throw storage_error(storage_errc::conflict, "late");
}
task<int> forever() {
  co_await sleep(10s);
  co_return 0;
}
task<int> await_op(st::op<int> o) { co_return co_await std::move(o); }
task<void> await_void(st::op<void> o) { co_await std::move(o); }

task<void> op_checks() {
  st::op<int> ready(7);
  expect(ready.await_ready(), "op: a value is ready (no frame)");
  expect(co_await await_op(std::move(ready)) == 7, "op: ready value");
  st::op<int> waiting(late(8));
  expect(!waiting.await_ready(), "op: a task is not ready");
  expect(co_await await_op(std::move(waiting)) == 8, "op: task value");
  storage_errc code = storage_errc::other;
  try {
    (void)co_await await_op(late_throw());
  } catch (const storage_error& e) {
    code = e.code();
  }
  expect(code == storage_errc::conflict, "op: an exception of the task reaches the awaiter, with its class");
  co_await await_void({});
  co_await await_void(st::op<void>([]() -> task<void> { co_await sleep(1ms); }()));
  expect(true, "op<void>: ready and task");
  bool resumed = false;
  {
    scope sc;
    sc.spawn([](bool& r) -> task<void> {
      (void)co_await st::op<int>(forever());
      r = true;
    }(resumed));
    co_await sleep(2ms);
    sc.request_stop();
    co_await sc.join();
  }
  expect(!resumed, "op: a stopped await does not resume the caller");
}

}  // namespace

int main() {
  event_loop loop;
  loop.run(op_checks());

  // ---- error classes ----
  storage_error plain("x");
  expect(plain.code() == storage_errc::other, "storage_error: the old constructor is class other");
  storage_error gone(storage_errc::unknown_outcome, "connection lost after sending");
  expect(gone.code() == storage_errc::unknown_outcome && std::string_view(gone.what()).contains("after sending"),
         "storage_error: class and text");

  // ---- URLs (moved from test_database) ----
  auto u = st::parse_url("postgres://u:p%40ss@h:5433/db?pool=4&sslmode=disable");
  expect(u.scheme == "postgres" && u.user == "u" && u.password == "p@ss" && u.host == "h" && u.port == 5433 &&
             u.path == "db" && u.query.at("pool") == "4" && u.query.at("sslmode") == "disable",
         "parse_url: every part, percent-decoded");
  auto sq = st::parse_url("sqlite:data/bot.db");
  expect(sq.scheme == "sqlite" && sq.path == "data/bot.db" && sq.host.empty(), "parse_url: sqlite:<path>");
  expect(st::parse_url("memory").scheme == "memory" && st::parse_url("tiered:cache+persistent").path == "cache+persistent",
         "parse_url: memory, tiered:a+b");
  std::string perr;
  try {
    st::parse_url("postgres://u:secret@h:port/db");
  } catch (const config_error& e) {
    perr = e.what();
  }
  expect(perr.contains("port") && !perr.contains("secret"), "parse_url: an error names the part, not the password: " + perr);
  return finish();
}
