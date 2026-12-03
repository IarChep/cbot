// The storage core: op<R>, error classes, the facet concepts a provider satisfies, URLs.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.pool;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.roles;
import cbot.storage.providers.redis;
import cbot.modules.scan;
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

// ---- pool<C> ----

struct gate_state {
  event gate;
  int running = 0, most = 0, resets = 0, connects = 0, calls = 0;
  std::deque<storage_errc> fail_next;  // the next exec calls fail with these classes
};
task<st::sql_result> gate_exec(gate_state& g, std::string sql) {
  ++g.calls;
  if (!g.fail_next.empty()) {
    auto c = g.fail_next.front();
    g.fail_next.pop_front();
    throw storage_error(c, "scripted failure");
  }
  g.most = std::max(g.most, ++g.running);
  struct down {
    int& r;
    ~down() { --r; }
  } d{g.running};
  if (sql == "wait") co_await g.gate.wait();
  co_return st::sql_result{};
}
struct gate_conn {
  gate_state* g;
  int id;
  st::op<st::sql_result> exec(st::statement_ref s, std::span<const st::sql_value>) {
    return gate_exec(*g, std::string(s.text));
  }
  st::op<void> reset() {
    ++g->resets;
    return {};
  }
};
static_assert(st::sql_connection<gate_conn>);

std::unique_ptr<st::pool<gate_conn>> make_pool(gate_state& g, std::size_t n) {
  return std::make_unique<st::pool<gate_conn>>(n, [&g]() -> st::op<gate_conn> { return gate_conn{&g, ++g.connects}; });
}
task<st::sql_result> run_on(st::pool<gate_conn>& p, std::string sql) {
  auto l = co_await p.acquire();
  co_return co_await l.run([&](gate_conn& c) { return c.exec({sql}, {}); });
}

task<void> pool_checks() {
  {  // lazy: no connection before the first statement; three at once on three, the fourth waits
    gate_state g;
    auto p = make_pool(g, 3);
    expect(g.connects == 0, "pool: connects lazily");
    co_await scope::run([&](scope& sc) -> task<void> {
      for (int i = 0; i < 4; ++i) sc.spawn([](st::pool<gate_conn>& pp) -> task<void> { (void)co_await run_on(pp, "wait"); }(*p));
      for (int i = 0; i < 5; ++i) co_await yield();
      expect(g.running == 3 && g.most == 3, std::format("pool: 3 statements at once with 3 connections ({})", g.most));
      g.gate.set();
    });
    expect(g.calls == 4 && g.running == 0 && g.connects == 3, "pool: the fourth ran on a freed connection");
  }
  {  // a statement stopped half-way: its connection is reset before the next statement
    gate_state g;
    auto p = make_pool(g, 1);
    co_await stopped_as_optional(scope::run([&](scope& sc) -> task<void> {
      sc.spawn([](st::pool<gate_conn>& pp) -> task<void> { (void)co_await run_on(pp, "wait"); }(*p));
      while (g.running == 0) co_await yield();
      sc.request_stop();
    }));
    (void)co_await run_on(*p, "next");
    expect(g.resets == 1, std::format("pool: a stopped statement resets its connection ({} resets)", g.resets));
  }
  {  // every connection leased: busy after busy_timeout, a timeout-class error, not a hang
    gate_state g;
    auto p = make_pool(g, 1);
    p->busy_timeout = 30ms;
    auto held = co_await p->acquire();
    storage_errc code = storage_errc::other;
    std::string what;
    try {
      (void)co_await run_on(*p, "x");
    } catch (const storage_error& e) {
      code = e.code(), what = e.what();
    }
    expect(code == storage_errc::timeout && what.contains("busy"), "pool: busy_timeout -> timeout: " + what);
  }
  {  // unavailable: the connection is dropped and the retry runs on a new one
    gate_state g;
    auto p = make_pool(g, 1);
    g.fail_next = {storage_errc::unavailable};
    auto r = co_await st::with_retry(*p, false, [](gate_conn& c) { return c.exec({"x"}, {}); });
    (void)r;
    expect(g.calls == 2 && g.connects == 2, std::format("with_retry: unavailable is retried on a new connection "
                                                        "(calls {}, connects {})", g.calls, g.connects));
  }
  {  // unknown_outcome, not idempotent: no retry
    gate_state g;
    auto p = make_pool(g, 1);
    g.fail_next = {storage_errc::unknown_outcome};
    storage_errc code = storage_errc::other;
    try {
      (void)co_await st::with_retry(*p, false, [](gate_conn& c) { return c.exec({"add"}, {}); });
    } catch (const storage_error& e) {
      code = e.code();
    }
    expect(code == storage_errc::unknown_outcome && g.calls == 1, "with_retry: unknown_outcome of a non-idempotent op is not retried");
    (void)co_await run_on(*p, "next");
    expect(g.connects == 2, "pool: a connection that lost its exchange is replaced");
  }
  {  // unknown_outcome, idempotent: retried once
    gate_state g;
    auto p = make_pool(g, 1);
    g.fail_next = {storage_errc::unknown_outcome};
    (void)co_await st::with_retry(*p, true, [](gate_conn& c) { return c.exec({"get"}, {}); });
    expect(g.calls == 2, "with_retry: unknown_outcome of an idempotent op is retried");
    g.fail_next = {storage_errc::unavailable, storage_errc::unavailable};
    storage_errc code = storage_errc::other;
    try {
      (void)co_await st::with_retry(*p, true, [](gate_conn& c) { return c.exec({"get"}, {}); });
    } catch (const storage_error& e) {
      code = e.code();
    }
    expect(code == storage_errc::unavailable, "with_retry: one retry only");
  }
  {  // other classes are not retried and keep the connection
    gate_state g;
    auto p = make_pool(g, 1);
    g.fail_next = {storage_errc::constraint};
    try {
      (void)co_await st::with_retry(*p, true, [](gate_conn& c) { return c.exec({"x"}, {}); });
    } catch (const storage_error&) {
    }
    (void)co_await run_on(*p, "next");
    expect(g.calls == 2 && g.connects == 1, "with_retry: a constraint error is not retried; the connection stays");
  }
}

// ---- sql_engine ----

struct log_state {
  std::vector<std::pair<int, std::string>> log;  // (connection, statement)
  event gate;
  int connects = 0;
  bool has(std::string_view sql) const {
    return std::ranges::any_of(log, [&](auto& e) { return e.second == sql; });
  }
  int conn_of(std::string_view sql) const {
    auto it = std::ranges::find_if(log, [&](auto& e) { return e.second == sql; });
    return it == log.end() ? -1 : it->first;
  }
};
task<st::sql_result> log_exec(log_state& s, int id, std::string sql) {
  s.log.emplace_back(id, sql);
  if (sql == "bad") throw storage_error(storage_errc::constraint, "bad statement");
  if (sql == "wait") co_await s.gate.wait();
  co_return st::sql_result{};
}
struct log_conn {
  log_state* s;
  int id;
  st::op<st::sql_result> exec(st::statement_ref r, std::span<const st::sql_value>) {
    return log_exec(*s, id, std::string(r.text));
  }
  st::op<void> reset() {
    s->log.emplace_back(id, "RESET");
    return {};
  }
};
struct log_sql {
  static constexpr st::sql_dialect dialect{.name = "log"};
  using connection = log_conn;
  log_state* s = nullptr;
  st::op<log_conn> connect() { return log_conn{s, ++s->connects}; }
  static task<log_sql> open(const st::url&) { co_return log_sql{}; }
};
struct log_sql_dollar {
  static constexpr st::sql_dialect dialect{.name = "log$", .placeholders = st::sql_dialect::placeholder_style::dollar};
  using connection = log_conn;
  log_state* s = nullptr;
  st::op<log_conn> connect() { return log_conn{s, ++s->connects}; }
  static task<log_sql_dollar> open(const st::url&) { co_return log_sql_dollar{}; }
};

task<void> engine_checks() {
  {  // a transaction commits on its own connection; a statement outside uses another
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 2);
    co_await scope::run([&](scope& sc) -> task<void> {
      sc.spawn(e.transaction([](st::sql_tx& tx) -> task<void> {
        co_await tx.query("in-tx");
        co_await tx.query("wait");
      }));
      for (int i = 0; i < 5; ++i) co_await yield();
      co_await e.query("outside");
      ls.gate.set();
    });
    expect(ls.conn_of("BEGIN") == ls.conn_of("in-tx") && ls.conn_of("BEGIN") == ls.conn_of("COMMIT") &&
               ls.conn_of("outside") != ls.conn_of("BEGIN"),
           "engine: a transaction holds its connection and commits");
  }
  {  // a failing body rolls back and rethrows
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 1);
    bool threw = false;
    try {
      co_await e.transaction([](st::sql_tx& tx) -> task<void> {
        co_await tx.query("x");
        throw std::runtime_error("body failed");
      });
    } catch (const std::runtime_error&) {
      threw = true;
    }
    expect(threw && ls.has("ROLLBACK") && !ls.has("COMMIT"), "engine: a failing body rolls back");
  }
  {  // a stopped body rolls back; the only connection is free again
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 1);
    co_await stopped_as_optional(scope::run([&](scope& sc) -> task<void> {
      sc.spawn(e.transaction([](st::sql_tx&) -> task<void> { co_await sleep(10s); }));
      for (int i = 0; i < 5; ++i) co_await yield();
      sc.request_stop();
    }));
    for (int i = 0; i < 5; ++i) co_await yield();
    co_await e.query("after");
    expect(ls.has("ROLLBACK") && ls.has("after"), "engine: a stopped transaction rolls back and frees its connection");
  }
  {  // nested transactions are refused
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 1);
    storage_errc code = storage_errc::other;
    try {
      co_await e.transaction([](st::sql_tx& tx) -> task<void> {
        co_await tx.transaction([](st::sql_tx&) -> task<void> { co_return; });
      });
    } catch (const storage_error& x) {
      code = x.code();
    }
    expect(code == storage_errc::invalid, "engine: a nested transaction is invalid");
  }
  {  // atomic batch: a failure in the 2nd -> nothing after it, rolled back, named
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 1);
    std::string what;
    storage_errc code = storage_errc::other;
    try {
      (void)co_await e.pipeline({{"a", {}}, {"bad", {}}, {"c", {}}});
    } catch (const storage_error& x) {
      what = x.what(), code = x.code();
    }
    expect(what.contains("statement 2") && code == storage_errc::constraint && ls.has("ROLLBACK") && !ls.has("c") &&
               !ls.has("COMMIT"),
           "engine: atomic batch, all or nothing: " + what);
  }
  {  // independent batch: each on its own; the failing one does not cancel the others
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 1);
    auto r = co_await e.pipeline_independent({{"a", {}}, {"bad", {}}, {"c", {}}});
    expect(r.size() == 3 && r[0].has_value() && !r[1].has_value() && r[1].error().code() == storage_errc::constraint &&
               r[2].has_value() && ls.has("c") && !ls.has("BEGIN"),
           "engine: independent batch, one result per statement");
  }
  {  // `?` -> `$n` for a dollar dialect, outside quotes
    expect(st::rewrite_placeholders("SELECT '?', ?, \"?\", ?", st::sql_dialect{.placeholders = st::sql_dialect::placeholder_style::dollar}) ==
               "SELECT '?', $1, \"?\", $2",
           "rewrite_placeholders: $n outside quotes");
    log_state ls;
    st::sql_engine<log_sql_dollar> e(log_sql_dollar{&ls}, 1);
    co_await e.query("SELECT ?", {std::int64_t{1}});
    expect(ls.has("SELECT $1"), "engine: a dollar dialect gets $n");
  }
  {  // the config binding: any_sql over an engine
    log_state ls;
    st::sql_engine<log_sql> e(log_sql{&ls}, 1);
    auto any = st::make_any_sql(e);
    co_await any.query("via-any");
    co_await any.transaction([](st::sql_tx& tx) -> task<void> { co_await tx.query("any-tx"); });
    expect(ls.has("via-any") && ls.has("any-tx") && any.dialect().name == "log", "any_sql: queries and transactions");
  }
}

}  // namespace

// ---- roles and provider registration (plan task 13) ----

// Named, not anonymous: these types end up in the frames of the library's exported templates
// (-Wsubobject-linkage).
namespace t13p {

// A records provider in a std::map, answering at once (ready ops): what a plugin author writes.
struct map_space {
  std::shared_ptr<std::map<std::string, st::record>> m;
  st::op<std::optional<st::record>> get(std::string k, st::record_opts) {
    auto it = m->find(k);
    return it == m->end() ? std::optional<st::record>{} : std::optional(it->second);
  }
  st::op<std::uint64_t> put(std::string k, std::string v, std::chrono::milliseconds, st::record_opts) {
    auto ver = st::next_version(m->contains(k) ? (*m)[k].version : 0);
    (*m)[k] = st::record{std::move(v), ver};
    return ver;
  }
  st::op<bool> create(std::string k, std::string v, std::chrono::milliseconds t, st::record_opts o) {
    if (m->contains(k)) return false;
    (void)put(std::move(k), std::move(v), t, o);
    return true;
  }
  st::op<bool> replace(std::string k, std::string v, std::uint64_t e, std::chrono::milliseconds t, st::record_opts o) {
    if (!m->contains(k) || (*m)[k].version != e) return false;
    (void)put(std::move(k), std::move(v), t, o);
    return true;
  }
  st::op<bool> remove(std::string k, std::optional<std::uint64_t>, st::record_opts) { return m->erase(k) > 0; }
  st::op<std::int64_t> add(std::string, std::int64_t d, st::record_opts) { return d; }
  st::op<std::vector<std::pair<std::string, st::record>>> scan(std::string, st::record_opts) {
    return std::vector<std::pair<std::string, st::record>>{};
  }
};
struct mydb {
  static constexpr st::capabilities caps{.cas = true};
  using space = map_space;
  std::string host;
  st::op<map_space> open_space(st::space_spec) { return map_space{std::make_shared<std::map<std::string, st::record>>()}; }
  static task<mydb> open(const st::url& u) { co_return mydb{u.host}; }
};
struct other_db : mydb {
  static task<other_db> open(const st::url&) { co_return other_db{}; }
};

}  // namespace t13p
using namespace t13p;

namespace t13 {  // a provider found by scanning a namespace, as cbot::app<^^t13> does
struct [[=cbot::storage_provider("annot")]] annot_db : mydb {
  static task<annot_db> open(const st::url&) { co_return annot_db{}; }
};
}  // namespace t13

namespace {

task<void> role_checks() {
  st::register_provider<mydb>("mydb");
  st::register_provider<mydb>("mydb");  // the same type again: nothing happens
  expect_throws<std::logic_error>([] { st::register_provider<other_db>("mydb"); }, "register_provider: a scheme taken by another type");
  auto r = co_await st::open_role("mydb://here");
  expect(r.scheme() == "mydb" && r.as<mydb>() && r.as<mydb>()->host == "here" && !r.as<st::redis_provider>() && !r.sql(),
         "open_role: a custom provider; as<P> only for its own type; no SQL");
  auto* sp = co_await r.records({"x"});
  (void)co_await sp->put("k", "v");
  expect((co_await sp->get("k"))->value == "v" && co_await r.records({"x"}) == sp, "role: a records space, opened once per name");

  auto sq = co_await st::open_role("sqlite::memory:");
  expect(sq.sql() != nullptr && sq.sql()->dialect().name == "sqlite", "open_role: sqlite gives SQL");
  auto* rs = co_await sq.records({"t13"});
  (void)co_await rs->put("k", "w");
  expect((co_await rs->get("k"))->value == "w", "role: a provider with SQL only gets records built over it");

  std::string err;
  try {
    (void)co_await st::open_role("nosuchdb://u:secret@h/x");
  } catch (const config_error& e) {
    err = e.what();
  }
  expect(err.contains("nosuchdb") && err.contains("sqlite") && err.contains("mydb") && !err.contains("secret"),
         "open_role: an unknown scheme lists the schemes, without the password: " + err);
  bool bad_pool = false;
  try {
    (void)co_await st::open_role("sqlite::memory:?pool=0");
  } catch (const config_error&) {
    bad_pool = true;
  }
  expect(bad_pool, "open_role: pool 0 is a config error");

  cbot::modules::register_providers<^^t13>();
  auto an = co_await st::open_role("annot://");
  expect(an.as<t13::annot_db>() != nullptr, "register_providers<^^ns>: an annotated provider is found by the scan");
  auto schemes = st::provider_schemes();
  expect(std::ranges::contains(schemes, std::string("memory")) && std::ranges::contains(schemes, std::string("redis")) &&
             std::ranges::contains(schemes, std::string("postgres")) && std::ranges::contains(schemes, std::string("annot")),
         "provider_schemes: built-in and registered");
}

}  // namespace

int main() {
  event_loop loop;
  loop.run(op_checks());
  loop.run(pool_checks());
  loop.run(engine_checks());
  loop.run(role_checks());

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
  auto sqq = st::parse_url("sqlite:data/bot.db?pool=3&sync=full");
  expect(sqq.path == "data/bot.db" && sqq.query.at("pool") == "3" && sqq.query.at("sync") == "full",
         "parse_url: sqlite:<path>?query");
  expect(st::parse_url("sqlite::memory:").path == ":memory:", "parse_url: sqlite::memory:");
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
