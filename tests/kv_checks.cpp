module cbot.testing.kv;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql_store;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.testing;

using namespace std::chrono_literals;

cbot::task<void> check_kv(cbot::storage::kv_store& kv, std::string name) {
  using cbot::task;
  co_await kv.set("ttl:short", "1", 1s);
  co_await kv.set("ttl:forever", "2");
  expect(co_await kv.get("ttl:short") == "1", name + " ttl: alive before expiry");
  co_await cbot::sleep(1100ms);
  expect(!(co_await kv.get("ttl:short")), name + " ttl: expired = absent");
  auto rest = co_await kv.scan("ttl:");
  expect(rest.size() == 1 && rest[0].first == "ttl:forever", name + " ttl: scan skips expired");
  co_await kv.remove("ttl:forever");

  expect(co_await kv.incr("n") == 1, name + " incr: absent = 0");
  expect(co_await kv.incr("n") == 2, name + " incr: 2");
  expect(co_await kv.incr("n") == 3, name + " incr: 3");
  expect(co_await kv.incr("n", -5) == -2, name + " incr: by -5");
  expect(co_await kv.get("n") == "-2", name + " incr: stored as decimal text");

  std::vector<task<std::int64_t>> many;
  for (int i = 0; i < 50; ++i) many.push_back(kv.incr("par"));
  co_await cbot::when_all(std::move(many));
  expect(co_await kv.get("par") == "50", name + " incr: 50 concurrent increments");

  co_await kv.set("word", "\"abc\"");
  bool threw = false;
  try {
    co_await kv.incr("word");
  } catch (const cbot::storage_error&) {
    threw = true;
  }
  expect(threw, name + " incr: non-integer value -> storage_error");
  co_await kv.remove("n");
  co_await kv.remove("par");
  co_await kv.remove("word");
  co_await check_kv_versions(kv, name);
}

// Versions and compare_and_set (spec E.1): every write raises the version; a CAS on the version it
// read wins once; a key deleted and written again never gets back an old version (no ABA).
cbot::task<void> check_kv_versions(cbot::storage::kv_store& kv, std::string name) {
  using cbot::task;
  using cbot::storage::capability;
  bool cas = (kv.capabilities() & std::uint32_t(capability::cas)) != 0;
  expect(cas, name + " capability cas");
  if (!cas) co_return;
  expect(!(co_await kv.get_versioned("v")), name + " versioned: absent");
  expect(co_await kv.compare_and_set("v", 0, "1"), name + " cas: 0 creates an absent key");
  expect(!(co_await kv.compare_and_set("v", 0, "2")), name + " cas: 0 fails when the key exists");
  auto a = co_await kv.get_versioned("v");
  expect(a && a->json == "1" && a->version > 0, name + " versioned: value and version");
  co_await kv.set("v", "3");
  auto b = co_await kv.get_versioned("v");
  expect(b && b->version > a->version, name + " versioned: set raises the version");
  expect(!(co_await kv.compare_and_set("v", a->version, "x")), name + " cas: a stale version fails");
  expect(co_await kv.compare_and_set("v", b->version, "4"), name + " cas: the current version wins");
  expect(co_await kv.get("v") == "4", name + " cas: the value is written");
  co_await kv.incr("v");
  auto c = co_await kv.get_versioned("v");
  expect(c && c->json == "5" && c->version > b->version, name + " versioned: incr raises the version");
  auto removed = co_await kv.remove("v");
  auto again = co_await kv.remove("v");
  expect(removed && !again, name + " remove: true once, then false");
  co_await kv.set("v", "6");
  auto d = co_await kv.get_versioned("v");
  expect(d && d->version > c->version, name + " versioned: a re-created key gets a newer version (no ABA)");
  expect(!(co_await kv.compare_and_set("v", c->version, "x")), name + " cas: the old version after a re-create fails");
  co_await kv.compare_and_set("ttl:v", 0, "1", std::chrono::seconds(1));
  co_await cbot::sleep(std::chrono::milliseconds(1100));
  expect(co_await kv.compare_and_set("ttl:v", 0, "2"), name + " cas: an expired key counts as absent");

  // 40 concurrent read-version / CAS / retry loops on one counter: exactly +40
  co_await kv.set("cnt", "0");
  std::vector<task<void>> adders;
  for (int i = 0; i < 40; ++i)
    adders.push_back([](cbot::storage::kv_store& k) -> task<void> {
      for (;;) {
        auto cur = co_await k.get_versioned("cnt");
        auto next = std::to_string(std::stoll(cur->json) + 1);
        if (co_await k.compare_and_set("cnt", cur->version, next)) co_return;
      }
    }(kv));
  co_await cbot::when_all(std::move(adders));
  expect(co_await kv.get("cnt") == "40", name + " cas: 40 concurrent increments by CAS");

  std::vector<std::pair<std::string, std::string>> items{{"m:a", "1"}, {"m:c", "3"}};
  co_await kv.set_many(items);
  std::vector<std::string> keys{"m:a", "m:b", "m:c"};
  auto got = co_await kv.get_many(keys);
  expect(got.size() == 3 && got[0] == "1" && !got[1] && got[2] == "3", name + " get_many: in order, gaps empty");
  for (auto k : {"v", "ttl:v", "cnt", "m:a", "m:c"}) co_await kv.remove(k);
}

cbot::task<void> check_store(cbot::storage::sql_store& db, std::string name) {
  using cbot::task;
  using cbot::storage::sql_value;
  {  // pipeline: results in order; a failing statement names its index, and nothing after it runs
    co_await db.query("CREATE TABLE pipe_t(a INTEGER)");
    std::vector<cbot::storage::sql_statement> ok{{"INSERT INTO pipe_t VALUES(?)", {std::int64_t{1}}},
                                                 {"INSERT INTO pipe_t VALUES(?)", {std::int64_t{2}}},
                                                 {"SELECT count(*) FROM pipe_t", {}}};
    auto r = co_await db.pipeline(std::move(ok));
    expect(r.size() == 3 && r[2].rows.at(0).at(0) == sql_value{std::int64_t{2}}, name + " pipeline: results in order");
    std::vector<cbot::storage::sql_statement> bad{{"INSERT INTO pipe_t VALUES(3)", {}},
                                                  {"INSERT INTO no_such_table VALUES(1)", {}},
                                                  {"INSERT INTO pipe_t VALUES(4)", {}}};
    std::string what;
    try {
      co_await db.pipeline(std::move(bad));
    } catch (const cbot::storage_error& e) {
      what = e.what();
    }
    auto cnt = co_await db.query("SELECT count(*) FROM pipe_t");
    expect(what.contains("statement 2") && cnt.rows.at(0).at(0) == sql_value{std::int64_t{2}},
           name + " pipeline: all or nothing, the failing statement named: " + what);
    co_await db.query("DROP TABLE pipe_t");
  }
  co_await db.query("CREATE TABLE tx_t(a INTEGER)");
  try {
    co_await db.transaction([name](cbot::storage::sql_database& tx) -> task<void> {
      auto& kv = dynamic_cast<cbot::storage::kv_store&>(tx);
      co_await kv.set("tx:k", "1");
      expect(co_await kv.get("tx:k") == "1", name + " tx: kv visible inside");
      co_await tx.query("INSERT INTO tx_t VALUES(1)");
      throw std::runtime_error("abort");
    });
    expect(false, name + " tx: exception propagates");
  } catch (const std::runtime_error&) {
  }
  expect(!(co_await db.get("tx:k")), name + " tx: kv write rolled back");
  auto cnt = co_await db.query("SELECT count(*) FROM tx_t");
  expect(cnt.rows.at(0).at(0) == sql_value{std::int64_t{0}}, name + " tx: sql write rolled back");

  co_await db.transaction([](cbot::storage::sql_database& tx) -> task<void> {
    co_await dynamic_cast<cbot::storage::kv_store&>(tx).set("tx:k", "2");
  });
  expect(co_await db.get("tx:k") == "2", name + " tx: commit");

  db.busy_timeout = 50ms;
  std::string what;
  co_await db.transaction([&](cbot::storage::sql_database&) -> task<void> {
    try {
      co_await db.get("tx:k");
    } catch (const cbot::storage_error& e) {
      what = e.what();
    }
  });
  expect(what.contains("tx"), name + " busy: storage_error naming tx: " + what);
  db.busy_timeout = 30s;
  co_await db.remove("tx:k");
  co_await db.query("DROP TABLE tx_t");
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

