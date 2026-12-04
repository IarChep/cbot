// The database facade over roles (storage spec 4.5, 5.1; plan task 17): typed KV in the role's kv
// collection, SQL, transactions over KV and SQL, migrations; shard_storage: roles by name, one open
// per distinct URL, an unknown role named with the configured ones.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.roles;
import cbot.storage.database;
import cbot.testing;
import cbot.testing.kv;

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
  std::map<std::string, std::string> roles{{"default", "sqlite::memory:"}, {"cache", "memory"}, {"persistent", "sqlite::memory:"}};
  auto st = loop.run(storage::shard_storage::open(roles, {}));
  auto& db = st->db();

  // --- roles ---
  expect(&st->db("persistent").role() == &db.role(), "one URL is opened once: two roles share it");
  std::string unknown;
  try {
    (void)st->db("nope");
  } catch (const storage_error& e) {
    unknown = e.what();
  }
  expect(unknown.contains("'nope'") && unknown.contains("cache, default, persistent"),
         "an unknown role names the configured ones: " + unknown);

  // --- KV ---
  loop.run(db.set("s", stats{3}));
  auto s = loop.run(db.get<stats>("s"));
  expect(s && s->n == 3, "kv: typed roundtrip");
  expect(!loop.run(db.get<stats>("missing")), "kv: missing -> nullopt");
  auto* raw = loop.run(db.role().records({"cbot_kv"}));  // the facade's own space
  (void)loop.run(raw->put("bad", "{oops"));
  expect(throws<storage_error>(loop, [](database& d) -> task<void> { (void)co_await d.get<stats>("bad"); }(db), "bad"),
         "kv: broken JSON -> storage_error naming the key");
  loop.run(db.set("p:2", stats{2}));
  loop.run(db.set("p:1", stats{1}));
  auto ps = loop.run(db.scan<stats>("p:"));
  expect(ps.size() == 2 && ps[0].first == "p:1" && ps[1].second.n == 2, "kv: scan sorted and typed");
  expect(loop.run([](database& d) -> task<std::int64_t> { co_return co_await d.incr("cnt", 5); }(db)) == 5, "kv: incr");
  loop.run(check_kv(db, "sqlite"));
  loop.run(check_kv(st->db("cache"), "memory"));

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

  // --- `?` counted at compile time (spec I.3); SQL made at run time: dynamic_sql, counted then ---
  static_assert(storage::count_placeholders("SELECT ?, ?") == 2);
  static_assert(storage::count_placeholders("SELECT 'a?b', ? FROM t") == 1, "not inside '...'");
  static_assert(storage::count_placeholders("SELECT 'it''s?', ?") == 1, "'' inside '...'");
  static_assert(storage::count_placeholders(R"(SELECT "c?" FROM t WHERE x = ?)") == 1, "not inside \"...\"");
  static_assert(storage::count_placeholders("SELECT 1 -- ?\n, ?") == 1, "not in -- comments");
  static_assert(storage::count_placeholders("SELECT /* ? */ ?") == 1, "not in /* */ comments");
  expect(storage::count_placeholders(std::string("SELECT ? -- ?")) == 1, "the same count at run time");
  std::string by_name = "SELECT age FROM users WHERE name = ?";
  expect(loop.run(db.one<int>(storage::dynamic_sql{by_name}, "Ann")) == 31, "dynamic_sql: run-time text");
  expect(throws<storage_error>(loop, db.one<int>(storage::dynamic_sql{by_name}), "1 placeholder(s), 0 argument(s)"),
         "dynamic_sql: a wrong count -> storage_error with both numbers");
  expect(throws<storage_error>(loop, db.exec(storage::dynamic_sql{"UPDATE users SET age = 1"}, 5), "0 placeholder(s), 1"),
         "dynamic_sql: exec too");

  // --- tx: KV and SQL together; the outer database waits, then fails ---
  loop.run(check_tx(db, "sqlite"));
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
  expect(throws<storage_error>(loop, db.tx([](database& tx) -> task<void> { co_await tx.tx([](database&) -> task<void> { co_return; }); }),
                               "nested"),
         "tx: a nested transaction is refused");
  {  // a role with records of its provider's own: KV is not part of its transactions, and says so
    auto& mem = st->db("cache");
    expect(mem.has_sql(), "memory: SQL in a temporary SQLite file");
    std::string why;
    try {
      loop.run(mem.tx([](database& tx) -> task<void> { co_await tx.set("k", 1); }));
    } catch (const storage_error& e) {
      why = e.what();
    }
    expect(why.contains("outside the transaction"), "memory: KV inside db.tx -> storage_error (unsupported): " + why);
  }

  // --- batches: the mode written in the call ---
  {
    std::vector<storage::sql_statement> two{{"INSERT INTO users(id, name, age) VALUES(7, 'x', 1)", {}},
                                            {"INSERT INTO no_such(id) VALUES(1)", {}}};
    auto r = loop.run(db.pipeline(storage::batch_mode::independent, std::move(two)));
    expect(r.size() == 2 && r[0] && !r[1] && r[1].error().code() == storage_errc::invalid,
           "pipeline(independent): one result per statement, a failure does not undo the others");
    expect(loop.run(db.one<std::int64_t>("SELECT count(*) FROM users WHERE id = 7")) == 1, "pipeline(independent): the first stays");
  }

  // --- migrations ---
  loop.run(db.migrate({"CREATE TABLE a(x)"}));
  loop.run(db.migrate({"CREATE TABLE a(x)", "CREATE TABLE b(y)"}));
  loop.run(db.migrate({"CREATE TABLE a(x)", "CREATE TABLE b(y)"}));  // nothing new: no-op
  expect(loop.run(db.one<std::int64_t>("SELECT count(*) FROM sqlite_master WHERE name IN ('a', 'b')")) == 2,
         "migrate: both steps applied once");
  expect(loop.run(db.one<std::int64_t>("SELECT version FROM cbot_schema")) == 2, "migrate: version stored");
  expect(throws<storage_error>(loop, db.migrate({}), "version"), "migrate: removed steps -> storage_error");

  // --- opening ---
  auto file = std::filesystem::temp_directory_path() / "cbot_open_test.db";
  std::filesystem::remove(file);
  {
    std::map<std::string, std::string> one{{"default", "sqlite:" + file.string()}};
    auto f = loop.run(storage::shard_storage::open(one, {}));
    expect(std::filesystem::exists(file), "sqlite:<path> creates the file");
  }
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
  std::string err;
  try {
    std::map<std::string, std::string> bad{{"default", "nosuchdb://user:secret@h/db"}};
    loop.run(storage::shard_storage::open(bad, {}));
  } catch (const config_error& e) {
    err = e.what();
  }
  expect(err.contains("memory") && err.contains("sqlite") && err.contains("nosuchdb") && !err.contains("secret"),
         "unknown scheme -> config_error listing the schemes, without the URL's password: " + err);
  return finish();
}
