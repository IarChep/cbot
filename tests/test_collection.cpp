// Collections (storage spec 5): typed K -> T over a role — columns in SQL for a row type, JSON in
// records otherwise; table and role from the type's annotations and the config; a user's own
// implementation of a collection, found by a scan.
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.roles;
import cbot.storage.collection;
import cbot.storage.sql_records;
import cbot.modules.scan;
import cbot.testing;

using namespace cbot;
namespace st = cbot::storage;

struct [[=cbot::table("people")]] person {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  std::optional<std::string> note;
  std::int32_t points = 0;
  [[=cbot::column("is_admin")]] bool admin = false;
  [[=cbot::version]] std::uint64_t version = 0;
};
struct prefs {  // not a row (a vector): JSON in records
  std::string lang;
  std::vector<int> pinned;
};

namespace t15 {
struct [[=cbot::collection_impl("fsm2")]] my_fsm {
  using key_type = std::int64_t;
  using value_type = std::string;
  inline static int calls = 0;
  explicit my_fsm(st::role_handle&) {}
  task<std::optional<std::string>> get(const std::int64_t&) {
    ++calls;
    co_return "mine";
  }
  task<std::uint64_t> put(const std::int64_t&, const std::string&) {
    ++calls;
    co_return 1;
  }
  task<bool> create(const std::int64_t&, const std::string&) { co_return true; }
  task<bool> replace(const std::int64_t&, const std::string&, std::uint64_t) { co_return true; }
  task<bool> remove(const std::int64_t&, std::optional<std::uint64_t>) { co_return true; }
};
}  // namespace t15

// A SQL engine whose dialect cannot list columns (a user's plugin without columns_query).
struct blind_engine {
  int calls = 0;
  task<st::sql_result> query(std::string, std::vector<st::sql_value> = {}) {
    ++calls;
    co_return st::sql_result{};
  }
};

task<std::int64_t> count(st::role_handle& r, std::string sql) {
  auto res = co_await r.sql()->query(std::move(sql));
  co_return std::get<std::int64_t>(res.rows.at(0).at(0));
}

task<void> suite() {
  auto sq = co_await st::open_role("sqlite::memory:");
  auto mem = co_await st::open_role("memory");
  std::map<std::string, st::role_handle*> roles{{"default", &sq}, {"cache", &mem}};
  std::map<std::string, st::collection_settings> settings{{"renamed", {.table = "bot_people"}}, {"cached", {.role = "cache"}}};
  st::collections cols(roles, settings);

  // a row type in SQL: one column per field
  auto& people = *co_await cols.open<std::int64_t, person>("people");
  auto v1 = co_await people.put(1, person{.id = 1, .name = "Ann", .points = 5, .admin = true});
  auto ann = co_await people.get(1);
  expect(ann && ann->id == 1 && ann->name == "Ann" && !ann->note && ann->points == 5 && ann->admin && ann->version == v1,
         "columns: every field back, the version in its field");
  expect(co_await count(sq, "SELECT count(*) FROM people WHERE id = 1 AND name = 'Ann' AND note IS NULL AND is_admin = 1") == 1,
         "columns: table from [[=cbot::table]], a column renamed by [[=cbot::column]], NULL for an empty optional");
  expect(!(co_await people.replace(1, person{.id = 1, .name = "x"}, v1 - 1)), "columns: replace with a stale version fails");
  expect(co_await people.replace(1, person{.id = 1, .name = "Bea", .note = "n"}, v1), "columns: replace with the current version");
  expect(!(co_await people.create(1, person{.id = 1})), "columns: create on an existing key fails");
  expect((co_await people.get(1))->note == "n", "columns: an optional with a value");
  expect(co_await people.remove(1), "columns: remove answers true");
  expect(!(co_await people.get(1)), "columns: a removed row is gone");
  for (std::int64_t k : {12, 3}) (void)co_await people.put(k, person{.id = k, .name = std::format("p{}", k)});
  auto all_people = co_await people.scan();
  expect(all_people.size() == 2 && all_people[0].first == 3 && all_people[0].second.id == 3 && all_people[1].second.name == "p12" && all_people[1].second.version > 0,
         "scan: an integer key, every row in key order, its key field and version");
  for (std::int64_t k : {12, 3}) (void)co_await people.remove(k);

  // get_many: in the order asked, absent keys empty; a SQL table in chunks of 256
  for (std::int64_t k = 1; k <= 300; ++k) (void)co_await people.put(k, person{.id = k, .name = std::format("g{}", k)});
  std::vector<std::int64_t> few{5, 404, 3};
  auto got_few = co_await people.get_many(few);
  expect(got_few.size() == 3 && got_few[0] && got_few[0]->value.id == 5 && got_few[0]->value.name == "g5" && got_few[0]->version > 0 && !got_few[1] && got_few[2] &&
             got_few[2]->value.id == 3,
         "get_many: values in the order of the keys, an absent key empty, with versions");
  std::vector<std::int64_t> many;
  for (std::int64_t k = 301; k >= 2; --k) many.push_back(k);  // 300 keys, 301 absent
  auto all_got = co_await people.get_many(many);
  bool in_order = all_got.size() == 300 && !all_got[0];
  for (std::size_t i = 1; i < all_got.size() && in_order; ++i) in_order = all_got[i] && all_got[i]->value.id == many[i];
  expect(in_order, "get_many: 300 keys (two chunks) in order");
  auto same = co_await people.get_many(std::vector<std::int64_t>{7, 7});
  expect(same.size() == 2 && same[0] && same[1] && same[1]->value.name == "g7", "get_many: a key asked twice fills both slots");
  for (std::int64_t k = 1; k <= 300; ++k) (void)co_await people.remove(k);

  // the config renames the table
  auto& renamed = *co_await cols.open<std::int64_t, person>("renamed");
  (void)co_await renamed.put(7, person{.id = 7, .name = "R"});
  expect(co_await count(sq, "SELECT count(*) FROM bot_people") == 1, "config: collections.<name>.table wins over the annotation");

  // not a row: JSON in records, in SQL and in memory
  auto& p = *co_await cols.open<std::string, prefs>("prefs");
  (void)co_await p.put("u1", prefs{"ru", {1, 2}});
  auto got = co_await p.get("u1");
  expect(got && got->lang == "ru" && got->pinned == std::vector<int>{1, 2}, "json: a round trip in SQL records");
  expect(co_await count(sq, "SELECT count(*) FROM cbot_prefs") == 1, "json: table cbot_<name> by default");
  auto& cached = *co_await cols.open<std::string, prefs>("cached");
  (void)co_await cached.put("u1", prefs{"en", {}});
  auto cached_many = co_await cached.get_many(std::vector<std::string>{"nope", "u1"});
  expect(cached_many.size() == 2 && !cached_many[0] && cached_many[1] && cached_many[1]->value.lang == "en" && cached_many[1]->version > 0,
         "get_many: records (memory) in order, with versions");
  auto in_cache = co_await cached.get("u1");
  auto in_sql = co_await p.get("u1");
  expect(in_cache->lang == "en" && in_sql->lang == "ru", "config: a collection in another role");

  // keys: a pair, separated by 0x1F; a part holding 0x1F is invalid
  auto& pairs = *co_await cols.open<std::pair<std::int64_t, std::int64_t>, std::string>("pairs");
  (void)co_await pairs.put({1, 2}, "a");
  (void)co_await pairs.put({1, 3}, "b");
  auto p12 = co_await pairs.get({1, 2});
  auto p13 = co_await pairs.get({1, 3});
  expect(*p12 == "a" && *p13 == "b", "keys: a pair");
  auto& spairs = *co_await cols.open<std::pair<std::string, std::string>, int>("spairs");
  storage_errc code = storage_errc::other;
  try {
    (void)co_await spairs.put({"a\x1f" "b", "c"}, 1);
  } catch (const storage_error& e) {
    code = e.code();
  }
  expect(code == storage_errc::invalid, "keys: a part holding 0x1F is invalid");

  // scan and add
  auto& words = *co_await cols.open<std::string, std::string>("words");
  for (auto k : {"a:1", "a:2", "b"}) (void)co_await words.put(k, k);
  auto a = co_await words.scan("a:");
  expect(a.size() == 2 && a[0].first == "a:1" && a[1].second == "a:2", "scan: by prefix, decoded");
  auto& counters = *co_await cols.open<std::string, std::int64_t>("counters");
  auto a1 = co_await counters.add("x", 2);
  auto a2 = co_await counters.add("x", 3);
  auto a3 = co_await counters.get("x");
  expect(a1 == 2 && a2 == 5 && a3 == 5, "add: an integer collection");

  // a user's implementation replaces the built-in one
  cbot::modules::register_collection_impls<^^t15>();
  auto& mine = *co_await cols.open<std::int64_t, std::string>("fsm2");
  auto m5 = co_await mine.get(5);
  expect(*m5 == "mine" && t15::my_fsm::calls == 1, "collection_impl: the user's implementation is used");
  bool mismatch = false;
  try {
    (void)co_await cols.open<std::string, std::string>("fsm2");
  } catch (const config_error&) {
    mismatch = true;
  }
  expect(mismatch, "collection_impl: another key or value type is a config error");
  expect(co_await cols.open<std::int64_t, person>("people") == &people, "collections: opened once per name");

  // schema from types (plan task 16; create / validate / off: the conformance suite, test_storage)
  {  // a records table from before versions (cbot_kv of phase 3): its rows get version 1, not 0 —
     // 0 means "absent" to compare_and_set, and a read-CAS loop on such a row would never end
    auto& d = sq.sql()->dialect();
    auto rs = st::build_record_statements(d, "cbot_old");
    std::vector<st::found_column> found{{"key", "TEXT", false, true}, {"value", "TEXT", false, false}, {"expires_at", "INTEGER", true, false}};
    auto plan = st::plan_schema(d, rs, found, st::schema_mode::create, "test");
    expect(plan.error.empty() && plan.run.size() == 1 && plan.run[0].contains("\"version\" INTEGER NOT NULL DEFAULT (1)"),
           "schema: a version column added to old rows starts at 1: " + (plan.run.empty() ? plan.error : plan.run[0]));
    found[2].type = "BIGINT";
    plan = st::plan_schema(d, rs, found, st::schema_mode::create, "test");
    expect(plan.error.contains("SELECT \"key\", \"value\", \"expires_at\", 1 FROM \"cbot_old\""),
           "schema: the rebuild SQL gives old rows version 1: " + plan.error);
  }
  auto ddl = st::schema_sql<person>(sq.sql()->dialect(), "people_ddl");
  expect(ddl.starts_with("CREATE TABLE IF NOT EXISTS \"people_ddl\"(\"id\" INTEGER PRIMARY KEY") &&
             ddl.contains("\"note\" TEXT,") && ddl.contains("\"is_admin\" INTEGER NOT NULL"),
         "schema_sql: sqlite DDL " + ddl);
  co_await sq.sql()->query(std::move(ddl));
  auto made = co_await count(sq, "SELECT COUNT(*) FROM pragma_table_info('people_ddl')");
  expect(made == 7, std::format("schema_sql: sqlite runs it ({} columns)", made));
  {  // a dialect without columns_query: create only creates, validate is a config error
    st::sql_dialect blind;
    auto stm = st::build_record_statements(blind, "cbot_blind");
    blind_engine e;
    co_await st::apply_schema(e, blind, stm, st::schema_mode::create, "collections.b");
    bool refused = false;
    try {
      co_await st::apply_schema(e, blind, stm, st::schema_mode::validate, "collections.b");
    } catch (const config_error&) {
      refused = true;
    }
    expect(e.calls == 1 && refused, "schema: a dialect that cannot list columns creates, and refuses validate");
  }
}

int main() {
  event_loop loop;
  loop.run(suite());
  return finish();
}
