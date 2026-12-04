module cbot.testing.storage;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.roles;
import cbot.storage.collection;

using namespace std::chrono_literals;

// The checks below report here (one check_provider at a time; its shards may check in parallel).
// GCC 16 cannot read back a module interface that defines coroutines, so they live in this file.
namespace {
struct run_report {
  std::atomic<int> checks{0}, failed{0};
  std::mutex m;
  std::vector<std::string> failures;
};
run_report* g_run = nullptr;
std::mutex g_one_run;
}  // namespace

void expect(bool ok, std::string_view what) {
  ++g_run->checks;
  if (ok) return;
  ++g_run->failed;
  std::println(std::cerr, "FAIL {}", what);
  std::lock_guard lock(g_run->m);
  g_run->failures.emplace_back(what);
}

cbot::task<void> check_kv_versions(cbot::storage::database& db, std::string name);

cbot::task<void> check_kv(cbot::storage::database& db, std::string name) {
  using cbot::task;
  co_await db.set("ttl:short", 1, 1s);
  co_await db.set("ttl:forever", 2);
  expect(co_await db.get<int>("ttl:short") == 1, name + " ttl: alive before expiry");
  co_await cbot::sleep(1100ms);
  expect(!(co_await db.get<int>("ttl:short")), name + " ttl: expired = absent");
  auto rest = co_await db.scan<int>("ttl:");
  expect(rest.size() == 1 && rest[0].first == "ttl:forever", name + " ttl: scan skips expired");
  co_await db.remove("ttl:forever");

  expect(co_await db.incr("n") == 1, name + " incr: absent = 0");
  expect(co_await db.incr("n") == 2, name + " incr: 2");
  expect(co_await db.incr("n") == 3, name + " incr: 3");
  expect(co_await db.incr("n", -5) == -2, name + " incr: by -5");
  expect(co_await db.get<std::int64_t>("n") == -2, name + " incr: stored as decimal text");

  std::vector<task<std::int64_t>> many;
  for (int i = 0; i < 50; ++i)
    many.push_back([](cbot::storage::database& d) -> task<std::int64_t> { co_return co_await d.incr("par"); }(db));
  co_await cbot::when_all(std::move(many));
  expect(co_await db.get<std::int64_t>("par") == 50, name + " incr: 50 concurrent increments");

  co_await db.set("word", std::string("abc"));
  bool threw = false;
  try {
    co_await db.incr("word");
  } catch (const cbot::storage_error&) {
    threw = true;
  }
  expect(threw, name + " incr: non-integer value -> storage_error");
  for (auto k : {"n", "par", "word"}) co_await db.remove(k);
  co_await check_kv_versions(db, name);
}

// Versions and compare_and_set (spec E.1): every write raises the version; a CAS on the version it
// read wins once; a key deleted and written again never gets back an old version (no ABA).
cbot::task<void> check_kv_versions(cbot::storage::database& db, std::string name) {
  using cbot::task;
  expect(!(co_await db.get_versioned<int>("v")), name + " versioned: absent");
  expect(co_await db.compare_and_set("v", 0, 1), name + " cas: 0 creates an absent key");
  expect(!(co_await db.compare_and_set("v", 0, 2)), name + " cas: 0 fails when the key exists");
  auto a = co_await db.get_versioned<int>("v");
  expect(a && a->value == 1 && a->version > 0, name + " versioned: value and version");
  co_await db.set("v", 3);
  auto b = co_await db.get_versioned<int>("v");
  expect(b && b->version > a->version, name + " versioned: set raises the version");
  expect(!(co_await db.compare_and_set("v", a->version, 9)), name + " cas: a stale version fails");
  expect(co_await db.compare_and_set("v", b->version, 4), name + " cas: the current version wins");
  expect(co_await db.get<int>("v") == 4, name + " cas: the value is written");
  co_await db.incr("v");
  auto c = co_await db.get_versioned<int>("v");
  expect(c && c->value == 5 && c->version > b->version, name + " versioned: incr raises the version");
  auto removed = co_await db.remove("v");
  auto again = co_await db.remove("v");
  expect(removed && !again, name + " remove: true once, then false");
  co_await db.set("v", 6);
  auto d = co_await db.get_versioned<int>("v");
  expect(d && d->version > c->version, name + " versioned: a re-created key gets a newer version (no ABA)");
  expect(!(co_await db.compare_and_set("v", c->version, 9)), name + " cas: the old version after a re-create fails");
  co_await db.compare_and_set("ttl:v", 0, 1, std::chrono::seconds(1));
  co_await cbot::sleep(std::chrono::milliseconds(1100));
  expect(co_await db.compare_and_set("ttl:v", 0, 2), name + " cas: an expired key counts as absent");

  // 40 concurrent read-version / CAS / retry loops on one counter: exactly +40
  co_await db.set("cnt", 0);
  std::vector<task<void>> adders;
  for (int i = 0; i < 40; ++i)
    adders.push_back([](cbot::storage::database& k) -> task<void> {
      for (;;) {
        auto cur = co_await k.get_versioned<int>("cnt");
        if (co_await k.compare_and_set("cnt", cur->version, cur->value + 1)) co_return;
      }
    }(db));
  co_await cbot::when_all(std::move(adders));
  expect(co_await db.get<int>("cnt") == 40, name + " cas: 40 concurrent increments by CAS");

  co_await db.set("m:a", 1);
  co_await db.set("m:c", 3);
  std::vector<std::string> keys{"m:a", "m:b", "m:c"};
  auto got = co_await db.get_many<int>(keys);
  expect(got.size() == 3 && got[0] == 1 && !got[1] && got[2] == 3, name + " get_many: in order, gaps empty");
  for (auto k : {"v", "ttl:v", "cnt", "m:a", "m:c"}) co_await db.remove(k);
}

cbot::task<void> check_tx(cbot::storage::database& db, std::string name) {
  using cbot::task;
  using cbot::storage::sql_value;
  using cbot::storage::database;
  {  // atomic batch: results in order; a failing statement names its index, and nothing after it runs
    co_await db.exec("DROP TABLE IF EXISTS pipe_t");
    co_await db.exec("CREATE TABLE pipe_t(a INTEGER)");
    std::vector<cbot::storage::sql_statement> ok{{"INSERT INTO pipe_t VALUES(?)", {std::int64_t{1}}},
                                                 {"INSERT INTO pipe_t VALUES(?)", {std::int64_t{2}}},
                                                 {"SELECT count(*) FROM pipe_t", {}}};
    auto r = co_await db.pipeline(cbot::storage::batch_mode::atomic, std::move(ok));
    expect(r.size() == 3 && r[2] && r[2]->rows.at(0).at(0) == sql_value{std::int64_t{2}}, name + " pipeline: results in order");
    std::vector<cbot::storage::sql_statement> bad{{"INSERT INTO pipe_t VALUES(3)", {}},
                                                  {"INSERT INTO no_such_table VALUES(1)", {}},
                                                  {"INSERT INTO pipe_t VALUES(4)", {}}};
    std::string what;
    try {
      co_await db.pipeline(cbot::storage::batch_mode::atomic, std::move(bad));
    } catch (const cbot::storage_error& e) {
      what = e.what();
    }
    auto cnt = co_await db.one<std::int64_t>("SELECT count(*) FROM pipe_t");
    expect(what.contains("statement 2") && cnt == 2, name + " pipeline: all or nothing, the failing statement named: " + what);
    co_await db.exec("DROP TABLE pipe_t");
  }
  co_await db.exec("DROP TABLE IF EXISTS tx_t");
  co_await db.exec("CREATE TABLE tx_t(a INTEGER)");
  bool propagated = false;
  try {
    co_await db.tx([name](database& tx) -> task<void> {
      co_await tx.set("tx:k", 1);
      auto inside = co_await tx.get<int>("tx:k");
      expect(inside == 1, name + " tx: kv visible inside");
      co_await tx.exec("INSERT INTO tx_t VALUES(1)");
      throw std::runtime_error("abort");
    });
  } catch (const std::runtime_error&) {
    propagated = true;
  }
  expect(propagated, name + " tx: exception propagates");
  expect(!(co_await db.get<int>("tx:k")), name + " tx: kv write rolled back");
  expect(co_await db.one<std::int64_t>("SELECT count(*) FROM tx_t") == 0, name + " tx: sql write rolled back");

  co_await db.tx([](database& tx) -> task<void> { co_await tx.set("tx:k", 2); });
  expect(co_await db.get<int>("tx:k") == 2, name + " tx: commit");

  db.sql().set_busy_timeout(50ms);  // a pool of 1: the outer database waits for the transaction
  std::string what;
  co_await db.tx([&](database&) -> task<void> {
    try {
      (void)co_await db.get<int>("tx:k");
    } catch (const cbot::storage_error& e) {
      what = e.what();
    }
  });
  expect(what.contains("transaction"), name + " busy: storage_error naming the transaction: " + what);
  db.sql().set_busy_timeout(cbot::storage::default_busy_timeout);
  co_await db.remove("tx:k");
  co_await db.exec("DROP TABLE tx_t");
}

namespace {
cbot::task<std::int64_t> count_rows(cbot::storage::any_sql& db) {
  auto r = co_await db.query("SELECT COUNT(*) FROM cbot_check_sql");
  co_return std::get<std::int64_t>(r.rows.at(0).at(0));
}
cbot::task<void> insert(cbot::storage::any_sql& db, std::int64_t id, std::string v) {
  co_await db.query("INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {id, std::move(v)});
}
}  // namespace

cbot::task<void> check_sql(cbot::storage::any_sql& db, std::string name) {
  using namespace cbot;
  using storage::sql_value;
  co_await db.query("DROP TABLE IF EXISTS cbot_check_sql");
  co_await db.query("CREATE TABLE cbot_check_sql(id BIGINT PRIMARY KEY, name TEXT)");
  co_await insert(db, 1, "a?'b");
  auto r = co_await db.query("SELECT id, name FROM cbot_check_sql WHERE id = ?", {std::int64_t{1}});
  expect(r.rows.size() == 1 && r.columns.size() == 2 && std::get<std::int64_t>(r.rows[0][0]) == 1 &&
             std::get<std::string>(r.rows[0][1]) == "a?'b",
         name + " sql: parameters and a row back");
  auto up = co_await db.query("UPDATE cbot_check_sql SET name = ? WHERE id = ?", {std::string("z"), std::int64_t{1}});
  expect(up.affected == 1, name + " sql: affected rows");

  // transactions: committed / rolled back on an exception
  co_await db.transaction([](storage::sql_tx& tx) -> task<void> {
    co_await tx.query("INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{2}, std::string("b")});
  });
  bool threw = false;
  try {
    co_await db.transaction([](storage::sql_tx& tx) -> task<void> {
      co_await tx.query("INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{3}, std::string("c")});
      throw std::runtime_error("body failed");
    });
  } catch (const std::runtime_error&) {
    threw = true;
  }
  auto rows_after_tx = co_await count_rows(db);
  expect(threw && rows_after_tx == 2, name + " sql: commit kept, a failing body rolled back");

  // a stopped transaction is rolled back and the pool is usable again
  co_await stopped_as_optional(scope::run([&](scope& sc) -> task<void> {
    sc.spawn(db.transaction([](storage::sql_tx& tx) -> task<void> {
      co_await tx.query("INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{4}, std::string("d")});
      co_await sleep(std::chrono::hours(1));
    }));
    co_await sleep(50ms);
    sc.request_stop();
  }));
  co_await sleep(50ms);  // the rollback runs in the engine's scope
  expect(co_await count_rows(db) == 2, name + " sql: a stopped transaction is rolled back");

  // atomic batch: a duplicate key in the 2nd -> none applied, class constraint, named
  std::string what;
  storage_errc code = storage_errc::other;
  try {
    std::vector<storage::sql_statement> batch;
    batch.push_back({"INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{10}, std::string("x")}});
    batch.push_back({"INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{1}, std::string("dup")}});
    batch.push_back({"INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{11}, std::string("y")}});
    (void)co_await db.pipeline(std::move(batch));
  } catch (const storage_error& e) {
    what = e.what(), code = e.code();
  }
  auto rows_after_atomic = co_await count_rows(db);
  expect(what.contains("statement 2") && code == storage_errc::constraint && rows_after_atomic == 2,
         name + " sql: atomic batch is all or nothing: " + what);

  // independent batch: the failing one does not undo the others
  std::vector<storage::sql_statement> batch;
  batch.push_back({"INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{20}, std::string("x")}});
  batch.push_back({"INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{1}, std::string("dup")}});
  batch.push_back({"INSERT INTO cbot_check_sql(id, name) VALUES(?, ?)", {std::int64_t{21}, std::string("y")}});
  auto ind = co_await db.pipeline_independent(std::move(batch));
  auto rows_after_independent = co_await count_rows(db);
  expect(ind.size() == 3 && ind[0] && !ind[1] && ind[1].error().code() == storage_errc::constraint && ind[2] &&
             rows_after_independent == 4,
         name + " sql: independent batch, one result each");

  // a syntax error is class invalid
  code = storage_errc::other;
  try {
    co_await db.query("SELEC nonsense");
  } catch (const storage_error& e) {
    code = e.code();
  }
  expect(code == storage_errc::invalid, name + " sql: a syntax error is class invalid");

  // parallel statements on the pool
  co_await scope::run([&](scope& sc) -> task<void> {
    for (std::int64_t i = 0; i < 6; ++i) sc.spawn(insert(db, 100 + i, "p"));
    co_return;
  });
  expect(co_await count_rows(db) == 10, name + " sql: parallel statements");
  co_await db.query("DROP TABLE cbot_check_sql");
}

cbot::task<void> check_records(cbot::storage::any_records& r, std::string name) {
  using namespace cbot;
  using storage::record;
  expect(!(co_await r.get("a")), name + " records: absent");
  auto v1 = co_await r.put("a", "1");
  auto a = co_await r.get("a");
  expect(a && a->value == "1" && a->version == v1 && v1 > 0, name + " records: put returns the version get sees");
  auto v2 = co_await r.put("a", "2");
  expect(v2 > v1, name + " records: every write raises the version");
  expect(!(co_await r.create("a", "x")), name + " records: create on an existing key fails");
  expect(co_await r.create("b", "1"), name + " records: create on an absent key");
  expect(!(co_await r.replace("a", "x", v1)), name + " records: replace with a stale version fails");
  expect(co_await r.replace("a", "3", v2), name + " records: replace with the current version");
  auto a3 = co_await r.get("a");
  expect(a3 && a3->value == "3" && a3->version > v2, name + " records: replace wrote a newer version");
  expect(!(co_await r.remove("a", v2)), name + " records: remove with a stale version fails");
  expect(co_await r.remove("a", a3->version), name + " records: remove with the current version");
  expect(!(co_await r.remove("a")), name + " records: remove of an absent key is false");
  co_await r.put("a", "4");
  auto a4 = co_await r.get("a");
  expect(a4 && a4->version > a3->version, name + " records: a re-created key gets a newer version (no ABA)");
  expect(co_await r.remove("b"), name + " records: remove without a version");

  // add
  auto n1 = co_await r.add("n", 1);
  auto n2 = co_await r.add("n", 1);
  auto n3 = co_await r.add("n", -5);
  expect(n1 == 1 && n2 == 2 && n3 == -3,
         name + " records: add, absent = 0");
  expect((co_await r.get("n"))->value == "-3", name + " records: add stores decimal text");
  storage_errc code = storage_errc::other;
  try {
    (void)co_await r.add("a", 1);  // "4": an integer, fine
    co_await r.put("w", "\"abc\"");
    (void)co_await r.add("w", 1);
  } catch (const storage_error& e) {
    code = e.code();
  }
  expect(code == storage_errc::invalid, name + " records: add on a non-integer is invalid");

  // scan: by key, a prefix only
  co_await r.put("s:2", "2");
  co_await r.put("s:1", "1");
  co_await r.put("s_x", "x");  // LIKE wildcards must not match the prefix "s:"
  auto sc = co_await r.scan("s:");
  expect(sc.size() == 2 && sc[0].first == "s:1" && sc[1].first == "s:2" && sc[1].second.value == "2",
         name + " records: scan by prefix, sorted");

  // TTL
  if (r.caps().ttl) {
    co_await r.put("t:short", "1", std::chrono::milliseconds(300));
    co_await r.put("t:long", "2");
    expect((co_await r.get("t:short")).has_value(), name + " records: alive before expiry");
    co_await sleep(std::chrono::milliseconds(450));
    expect(!(co_await r.get("t:short")), name + " records: expired = absent");
    expect((co_await r.scan("t:")).size() == 1, name + " records: scan skips expired");
    expect(co_await r.create("t:short", "3"), name + " records: create over an expired key");
  }

  // 40 concurrent read / replace / retry loops on one counter: exactly +40
  co_await r.put("cnt", "0");
  std::vector<task<void>> adders;
  for (int i = 0; i < 40; ++i)
    adders.push_back([](storage::any_records& rr) -> task<void> {
      for (;;) {
        auto cur = co_await rr.get("cnt");
        auto next = std::to_string(std::stoll(cur->value) + 1);
        if (co_await rr.replace("cnt", next, cur->version)) co_return;
      }
    }(r));
  co_await when_all(std::move(adders));
  expect((co_await r.get("cnt"))->value == "40", name + " records: 40 concurrent increments by replace");
  for (auto k : {"a", "n", "w", "s:1", "s:2", "s_x", "t:short", "t:long", "cnt"}) co_await r.remove(k);
}

cbot::task<void> check_errors(cbot::storage::any_sql& db, std::size_t pool_size, std::string name) {
  using namespace cbot;
  co_await db.query("DROP TABLE IF EXISTS cbot_check_err");
  co_await db.query("CREATE TABLE cbot_check_err(id BIGINT PRIMARY KEY)");
  co_await db.query("INSERT INTO cbot_check_err(id) VALUES(?)", {std::int64_t{1}});
  auto code_of = [](storage::any_sql& d, std::string sql, std::vector<storage::sql_value> p) -> task<storage_errc> {
    storage_errc c = storage_errc::other;
    try {
      co_await d.query(std::move(sql), std::move(p));
    } catch (const storage_error& e) {
      c = e.code();
    }
    co_return c;
  };
  expect(co_await code_of(db, "INSERT INTO cbot_check_err(id) VALUES(?)", {std::int64_t{1}}) == storage_errc::constraint,
         name + " errors: a duplicate key is constraint");
  expect(co_await code_of(db, "SELECT * FROM no_such_table_here", {}) == storage_errc::invalid,
         name + " errors: an unknown table is invalid");
  // every connection held by a transaction: the next statement waits busy_timeout, then timeout
  db.set_busy_timeout(std::chrono::milliseconds(100));
  event release;
  storage_errc busy = storage_errc::other;
  co_await scope::run([&](scope& sc) -> task<void> {
    for (std::size_t i = 0; i < pool_size; ++i)
      sc.spawn(db.transaction([&release](storage::sql_tx&) -> task<void> { co_await release.wait(); }));
    co_await sleep(std::chrono::milliseconds(50));
    busy = co_await code_of(db, "SELECT 1", {});
    release.set();
  });
  db.set_busy_timeout(storage::default_busy_timeout);
  expect(busy == storage_errc::timeout, name + " errors: a full pool is timeout");
  co_await db.query("DROP TABLE cbot_check_err");
}

namespace schema_types {
struct v1 {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
};
struct v2 {  // two fields more
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  std::int32_t level = 0;
  std::optional<std::string> note;
};
struct name_real {  // name: text -> a number
  [[=cbot::key]] std::int64_t id = 0;
  double name = 0;
};
struct level_text {  // level: integer -> text, a change every database can convert
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  std::string level;
  std::optional<std::string> note;
};
struct two_wrong {  // name may be NULL; level: text (after the migration) -> a number
  [[=cbot::key]] std::int64_t id = 0;
  std::optional<std::string> name;
  double level = 0;
};
}  // namespace schema_types

namespace {
// Opens collection `cname` of type T on the table cbot_sch with a schema mode; the config_error text, or "".
template <class T>
cbot::task<std::string> open_error(cbot::storage::role_handle& role, std::string cname, std::string table, std::string mode) {
  namespace st = cbot::storage;
  std::map<std::string, st::role_handle*> roles{{"default", &role}};
  std::map<std::string, st::collection_settings> settings;
  settings[cname] = st::collection_settings{.table = std::move(table), .schema = std::move(mode)};
  st::collections cols(std::move(roles), std::move(settings));
  std::string text;
  try {
    (void)co_await cols.open<std::int64_t, T>(cname);
  } catch (const cbot::config_error& e) {
    text = e.what();
  }
  co_return text;
}
template <class T>
cbot::task<void> open_into(cbot::storage::role_handle& role, std::string cname, std::string table, std::string& out) {
  out = co_await open_error<T>(role, std::move(cname), std::move(table), "create");
}
}  // namespace

cbot::task<void> check_schema(cbot::storage::role_handle& role, std::string name) {
  namespace st = cbot::storage;
  using namespace schema_types;
  auto& sql = *role.sql();
  for (auto t : {"cbot_sch", "cbot_sch_none", "cbot_sch_off", "cbot_sch_new", "cbot_sch_race"}) co_await sql.query(std::format("DROP TABLE IF EXISTS {}", t));

  // a missing table is created, a row written
  auto created = co_await open_error<v1>(role, "s1", "cbot_sch", "create");
  expect(created.empty(), name + " schema: a missing table is created " + created);
  {
    std::map<std::string, st::role_handle*> roles{{"default", &role}};
    std::map<std::string, st::collection_settings> settings{{"s1", {.table = "cbot_sch"}}};
    st::collections cols(std::move(roles), std::move(settings));
    auto& c = *co_await cols.open<std::int64_t, v1>("s1");
    (void)co_await c.put(1, v1{.id = 1, .name = "a"});
  }

  // two fields more: columns added, the row kept
  {
    std::map<std::string, st::role_handle*> roles{{"default", &role}};
    std::map<std::string, st::collection_settings> settings{{"s2", {.table = "cbot_sch"}}};
    st::collections cols(std::move(roles), std::move(settings));
    auto& c = *co_await cols.open<std::int64_t, v2>("s2");
    auto row = co_await c.get(1);
    expect(row && row->name == "a" && row->level == 0 && !row->note, name + " schema: new columns added, the row kept");
    (void)co_await c.put(2, v2{.id = 2, .name = "b", .level = 3, .note = "n"});
    auto row2 = co_await c.get(2);
    expect(row2 && row2->level == 3 && row2->note == "n", name + " schema: the new columns hold values");
  }

  // a changed type under create: the start fails with SQL, the table is as it was
  auto changed = co_await open_error<name_real>(role, "s3", "cbot_sch", "create");
  expect(changed.contains("cbot_sch.name: expected") && changed.contains("ALTER TABLE"),
         name + " schema: a changed type fails with the SQL to migrate: " + changed);
  auto unchanged = co_await open_error<v2>(role, "s4", "cbot_sch", "validate");
  expect(unchanged.empty(), name + " schema: the failed start changed nothing " + unchanged);

  // the SQL the error offers migrates the table: validate passes after it, the rows are kept
  auto offer = co_await open_error<level_text>(role, "s9", "cbot_sch", "create");
  std::vector<std::string> steps;
  if (auto at = offer.find("then start again:"); at != offer.npos)
    for (auto line : std::views::split(std::string_view(offer).substr(at), '\n') | std::views::drop(1)) {
      std::string_view s(line.begin(), line.end());
      while (s.starts_with(' ')) s.remove_prefix(1);
      if (s.ends_with(';')) s.remove_suffix(1);
      if (!s.empty() && s != "BEGIN" && s != "COMMIT") steps.emplace_back(s);  // one statement per pool call
    }
  expect(!steps.empty(), name + " schema: the error offers SQL: " + offer);
  for (auto& s : steps) co_await sql.query(std::move(s));
  auto migrated = co_await open_error<level_text>(role, "s10", "cbot_sch", "validate");
  expect(migrated.empty(), name + " schema: after the offered SQL the table matches " + migrated);
  {
    std::map<std::string, st::role_handle*> roles{{"default", &role}};
    std::map<std::string, st::collection_settings> settings{{"s11", {.table = "cbot_sch"}}};
    st::collections cols(std::move(roles), std::move(settings));
    auto& c = *co_await cols.open<std::int64_t, level_text>("s11");
    auto row = co_await c.get(2);
    expect(row && row->name == "b" && row->level == "3" && row->note == "n", name + " schema: the offered SQL kept the rows");
  }

  // validate lists every difference and writes nothing
  auto both = co_await open_error<two_wrong>(role, "s5", "cbot_sch", "validate");
  expect(both.contains("cbot_sch.name: expected") && both.contains("cbot_sch.level: expected"),
         name + " schema: validate lists both differences: " + both);

  // a column of the user's is not an error
  co_await sql.query(std::format("ALTER TABLE cbot_sch ADD COLUMN extra {}", sql.dialect().int_type));
  auto extra = co_await open_error<v1>(role, "s6", "cbot_sch", "validate");
  expect(extra.empty(), name + " schema: an extra column is not an error " + extra);

  // validate on a missing table; off creates nothing
  auto none = co_await open_error<v1>(role, "s7", "cbot_sch_none", "validate");
  expect(none.contains("missing") && none.contains("CREATE TABLE"), name + " schema: validate, a missing table: " + none);
  auto off = co_await open_error<v1>(role, "s8", "cbot_sch_off", "off");
  auto cols = co_await sql.query(std::string(sql.dialect().columns_query), {st::sql_value(std::string("cbot_sch_off"))});
  expect(off.empty() && cols.rows.empty(), name + " schema: off creates nothing");

  // shards open one new table at once (Postgres races on its catalog: 23505): every open succeeds,
  // first creating the table, then adding columns
  std::array<std::string, 4> made, grown;
  co_await cbot::scope::run([&](cbot::scope& sc) -> cbot::task<void> {
    for (std::size_t i = 0; i < made.size(); ++i) sc.spawn(open_into<v1>(role, std::format("r{}", i), "cbot_sch_race", made[i]));
    co_return;
  });
  co_await cbot::scope::run([&](cbot::scope& sc) -> cbot::task<void> {
    for (std::size_t i = 0; i < grown.size(); ++i) sc.spawn(open_into<v2>(role, std::format("g{}", i), "cbot_sch_race", grown[i]));
    co_return;
  });
  expect(std::ranges::all_of(made, &std::string::empty) && std::ranges::all_of(grown, &std::string::empty),
         name + " schema: concurrent opens all succeed: " + made[0] + made[1] + made[2] + made[3] + grown[0] + grown[1] + grown[2] + grown[3]);
}

// ---- check_provider ----

namespace {

struct shared_state {
  std::string url, name;
  std::size_t pool = 1;
  std::size_t shards = 1;
  std::atomic<std::size_t> opened{0};
  std::atomic<bool> suite_done{false};
  std::atomic<bool> suite_failed{false};  // shard 0's suite threw: the others must not wait for more
  std::atomic<std::size_t> cas_started{0}, cas_done{0};
};

// Leftovers of an earlier run (a test database is reused): the KV and the record space the suite uses.
cbot::task<void> clear(cbot::storage::any_records& r) {
  auto left = co_await r.scan(std::string());
  for (auto& [k, rec] : left) (void)co_await r.remove(k, std::nullopt);
}

cbot::task<void> suite(cbot::storage::shard_storage& st, shared_state& s) {
  auto& db = st.db();
  auto& role = st.role("default");
  auto* records = co_await role.records({"cbot_check", true});
  co_await clear(db.kv());
  co_await clear(*records);
  co_await check_kv(db, s.name);
  if (auto* sql = role.sql()) {
    co_await check_sql(*sql, s.name);
    co_await check_errors(*sql, s.pool, s.name);
    if (role.records_over_sql()) {  // collections are tables of this SQL (not of memory's, say)
      if (s.pool == 1) co_await check_tx(db, s.name);
      co_await check_schema(role, s.name);
    }
  }
  co_await check_records(*records, s.name);
}

// Every shard at once: read the version, compare-and-set +1, retry on a conflict.
cbot::task<void> cas_together(cbot::storage::database& db, int loops) {
  cbot::storage::kv_opts o{.shard_hint = 0};
  for (int i = 0; i < loops; ++i)
    for (;;) {
      auto cur = co_await db.get_versioned<int>("check:shared", o);
      std::uint64_t version = cur ? cur->version : 0;
      int value = cur ? cur->value : 0;
      if (co_await db.compare_and_set("check:shared", version, value + 1, {}, o)) break;
    }
}

cbot::task<void> wait_until(const std::function<bool()>& ready) {
  while (!ready()) co_await cbot::sleep(1ms);
}

cbot::task<void> shard_work(std::size_t i, shared_state& s);

// A shard that fails stops the others: they would wait for it forever (as cbot::bot's shards do).
cbot::task<void> shard_main(std::size_t i, shared_state& s) {
  std::exception_ptr failure;
  try {
    co_await shard_work(i, s);
  } catch (...) {
    failure = std::current_exception();
  }
  if (!failure) co_return;
  cbot::shards::current()->stop();
  std::rethrow_exception(failure);
}

cbot::task<void> shard_work(std::size_t i, shared_state& s) {
  std::map<std::string, std::string> roles{{"default", s.url}};
  auto st = co_await cbot::storage::shard_storage::open(std::move(roles), {});
  s.opened.fetch_add(1);
  co_await wait_until([&] { return s.opened.load() == s.shards; });
  if (i == 0) {
    std::exception_ptr failure;
    try {
      co_await suite(*st, s);
    } catch (...) {
      failure = std::current_exception();
    }
    if (failure) s.suite_failed.store(true);
    s.suite_done.store(true);  // also on a failure: the other shards wait for it
    if (failure) std::rethrow_exception(failure);
  } else {
    co_await wait_until([&] { return s.suite_done.load(); });  // shard 0 may still reach this shard's partition
  }
  if (s.shards > 1 && !s.suite_failed.load()) {
    constexpr int loops = 25;
    if (i == 0) (void)co_await st->db().remove("check:shared", {.shard_hint = 0});
    s.cas_started.fetch_add(1);
    co_await wait_until([&] { return s.cas_started.load() == s.shards; });
    co_await cas_together(st->db(), loops);
    s.cas_done.fetch_add(1);
    co_await wait_until([&] { return s.cas_done.load() == s.shards; });
    if (i == 0) {
      auto total = co_await st->db().get<int>("check:shared", {.shard_hint = 0});
      expect(total == loops * int(s.shards),
             std::format("{} cas: {} shards x {} read-CAS-retry loops on one key = {} (got {})", s.name, s.shards, loops,
                         loops * int(s.shards), total.value_or(-1)));
      (void)co_await st->db().remove("check:shared", {.shard_hint = 0});
    }
  }
}

}  // namespace

namespace cbot::storage::testing {

check_report check_provider(std::string url, check_options o) {
  std::lock_guard one(g_one_run);
  run_report rep;
  g_run = &rep;
  shared_state s;
  auto u = parse_url(url);
  s.url = std::move(url);
  s.name = o.name.empty() ? u.scheme : o.name;
  if (auto it = u.query.find("pool"); it != u.query.end()) s.pool = std::max<std::size_t>(1, std::stoul(it->second));
  s.shards = std::max<std::size_t>(1, o.threads);
  std::exception_ptr failure;
  std::jthread([&] {  // threads of its own: the caller's thread may have an event loop
    try {
      shards rt({.threads = s.shards});
      rt.run<void>([&](std::size_t i) { return shard_main(i, s); });
    } catch (...) {
      failure = std::current_exception();
    }
  }).join();
  if (failure) {
    try {
      std::rethrow_exception(failure);
    } catch (const std::exception& e) {
      expect(false, std::format("{}: the suite stopped: {}", s.name, e.what()));
    } catch (...) {
      expect(false, std::format("{}: the suite stopped: an unknown exception", s.name));
    }
  }
  g_run = nullptr;
  check_report out{rep.checks.load(), rep.failed.load(), std::move(rep.failures)};
  std::println(std::cerr, "{}: {} checks, {} failed", s.name, out.checks, out.failed);
  return out;
}

}  // namespace cbot::storage::testing
