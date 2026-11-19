import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.memory;
import cbot.storage.database;
import cbot.storage.sqlite;
import cbot.storage.open;
import cbot.storage.redis;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using storage::database;

struct stats {
  int n = 0;
};
struct user_row {
  std::int64_t id;
  std::string name;
  int age;
  std::optional<std::string> note;
};
struct id_only {
  std::int64_t id;
  std::string name;  // required, but the query below does not select it
};

template <class E, class T>
bool throws(cbot::event_loop& loop, cbot::task<T> t, std::string_view contains = {}) {
  try {
    loop.run(std::move(t));
  } catch (const E& e) {
    return std::string_view(e.what()).contains(contains);
  }
  return false;
}

int main() {
  cbot::event_loop loop;
  auto store = loop.run(storage::open_sqlite(":memory:"));
  database db(store, store);

  // --- KV ---
  loop.run(db.set("s", stats{3}));
  auto s = loop.run(db.get<stats>("s"));
  expect(s && s->n == 3, "kv: typed roundtrip");
  expect(!loop.run(db.get<stats>("missing")), "kv: missing -> nullopt");
  loop.run(store->set("bad", "{oops"));
  expect(throws<storage_error>(loop, db.get<stats>("bad"), "bad"), "kv: broken JSON -> storage_error naming the key");
  loop.run(db.set("p:2", stats{2}));
  loop.run(db.set("p:1", stats{1}));
  auto ps = loop.run(db.scan<stats>("p:"));
  expect(ps.size() == 2 && ps[0].first == "p:1" && ps[1].second.n == 2, "kv: scan sorted and typed");
  expect(loop.run(db.incr("cnt", 5)) == 5, "kv: incr");

  // --- SQL ---
  loop.run(db.exec("CREATE TABLE users(id INTEGER, name TEXT, age INTEGER, note TEXT)"));
  expect(loop.run(db.insert("users", user_row{1, "Ann", 30, std::nullopt})) == 1, "insert: one row");
  auto rows = loop.run(db.query<user_row>("SELECT * FROM users WHERE age > ?", 18));
  expect(rows.size() == 1 && rows[0].name == "Ann" && rows[0].age == 30 && !rows[0].note, "query: row mapped, NULL -> nullopt");
  expect(loop.run(db.one<std::int64_t>("SELECT count(*) FROM users")) == 1, "one: scalar");
  expect(!loop.run(db.one<user_row>("SELECT * FROM users WHERE id = ?", 99)), "one: no row -> nullopt");
  expect(loop.run(db.exec("UPDATE users SET age = ? WHERE id = ?", 31, 1)) == 1, "exec: affected rows");
  std::optional<std::string> note = "hi";
  loop.run(db.exec("UPDATE users SET note = ? WHERE name = ?", note, "Ann"));
  expect(loop.run(db.one<std::string>("SELECT note FROM users")) == "hi", "params: optional + string literal");
  expect(throws<storage_error>(loop, db.query<id_only>("SELECT id FROM users"), "name"),
         "missing column for a required field -> storage_error naming it");
  expect(throws<storage_error>(loop, db.query<int>("SELECT name FROM users"), "name"), "wrong type -> storage_error");
  expect_throws<std::invalid_argument>([&] { (void)db.insert("users; drop", user_row{}); }, "insert: bad table name");

  // --- tx ---
  bool threw = false;
  try {
    loop.run(db.tx([](database& tx) -> cbot::task<void> {
      co_await tx.exec("INSERT INTO users(id, name, age) VALUES(2, 'Bob', 5)");
      throw std::runtime_error("abort");
    }));
  } catch (const std::runtime_error&) {
    threw = true;
  }
  expect(threw && loop.run(db.one<std::int64_t>("SELECT count(*) FROM users")) == 1, "tx: rollback, exception propagates");

  // Review Focus 1: the outer database inside tx waits for the transaction, then fails clearly;
  // the `tx` argument's KV and SQL roll back together
  store->busy_timeout = 50ms;
  std::string what;
  try {
    loop.run(db.tx([&](database& tx) -> cbot::task<void> {
      try {
        co_await db.get<int>("k");
      } catch (const storage_error& e) {
        what = e.what();
      }
      co_await tx.set("k", 1);
      expect(co_await tx.get<int>("k") == 1, "tx: kv visible inside");
      co_await tx.exec("INSERT INTO users(id, name, age) VALUES(3, 'Cy', 7)");
      throw std::runtime_error("undo both");
    }));
  } catch (const std::runtime_error&) {
  }
  store->busy_timeout = 30s;
  expect(what.contains("tx"), "outer db inside tx -> storage_error mentioning tx: " + what);
  expect(!loop.run(db.get<int>("k")) && loop.run(db.one<std::int64_t>("SELECT count(*) FROM users")) == 1,
         "tx: kv and sql rolled back together");

  // --- migrations ---
  loop.run(db.migrate({"CREATE TABLE a(x)"}));
  loop.run(db.migrate({"CREATE TABLE a(x)", "CREATE TABLE b(y)"}));
  loop.run(db.migrate({"CREATE TABLE a(x)", "CREATE TABLE b(y)"}));  // nothing new: no-op
  expect(loop.run(db.one<std::int64_t>("SELECT count(*) FROM sqlite_master WHERE name IN ('a', 'b')")) == 2,
         "migrate: both steps applied once");
  expect(loop.run(db.one<std::int64_t>("SELECT version FROM cbot_schema")) == 2, "migrate: version stored");
  expect(throws<storage_error>(loop, db.migrate({}), "version"), "migrate: removed steps -> storage_error");

  // --- KV-only storage ---
  database mem(storage::make_memory_kv());
  expect(!mem.has_sql(), "memory: no SQL");
  expect(throws<storage_error>(loop, mem.query<int>("SELECT 1"), "SQL needs sqlite or postgres"),
         "memory: SQL -> storage_error");
  loop.run(mem.set("m", stats{4}));
  expect(loop.run(mem.get<stats>("m"))->n == 4, "memory: KV works");

  // --- open_storage(url) ---
  auto opened = loop.run(storage::open_storage("memory"));
  expect(opened.has_sql(), "open_storage(memory): SQLite :memory: when SQLite is built in");
  expect(loop.run(opened.incr("x")) == 1, "open_storage(memory): KV works");
  auto file = std::filesystem::temp_directory_path() / "cbot_open_test.db";
  std::filesystem::remove(file);
  {
    auto f = loop.run(storage::open_storage("sqlite:" + file.string()));
    expect(std::filesystem::exists(file), "open_storage(sqlite:<path>) creates the file");
  }
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
  std::string err;
  try {
    loop.run(storage::open_storage("mysql://user:secret@h/db"));
  } catch (const config_error& e) {
    err = e.what();
  }
  expect(err.contains("memory") && err.contains("mysql") && !err.contains("secret"),
         "unknown kind -> config_error listing kinds, without the URL's password: " + err);
  auto r = storage::parse_redis_url("redis://:pw@h:7000/2?prefix=b:");
  expect(r.host == "h" && r.port == 7000 && r.password == "pw" && r.db == 2 && r.prefix == "b:", "parse_redis_url: full");
  auto r2 = storage::parse_redis_url("redis://h");
  expect(r2.host == "h" && r2.port == 6379 && r2.password.empty() && r2.db == 0 && r2.prefix.empty(),
         "parse_redis_url: defaults");
  expect_throws<config_error>([] { storage::parse_redis_url("redis://h:port"); }, "parse_redis_url: bad port");
  return finish();
}
