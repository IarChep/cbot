module cbot.testing.kv;
import std;
import cbot.error;
import cbot.net;
import cbot.storage;
import cbot.storage.sql_store;
import cbot.testing;

using namespace std::chrono_literals;

cbot::net::task<void> check_kv(cbot::storage::kv_store& kv, std::string name) {
  using cbot::net::task;
  co_await kv.set("ttl:short", "1", 1s);
  co_await kv.set("ttl:forever", "2");
  expect(co_await kv.get("ttl:short") == "1", name + " ttl: alive before expiry");
  co_await cbot::net::sleep(1100ms);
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
  co_await cbot::net::all(std::move(many));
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
}

cbot::net::task<void> check_store(cbot::storage::sql_store& db, std::string name) {
  using cbot::net::task;
  using cbot::storage::sql_value;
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
