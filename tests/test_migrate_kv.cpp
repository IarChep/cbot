// lib/tools/migrate_cbot_kv.sql (plan task 24): an old single-table database, as phase 3 and early
// phase 4 wrote it, moved to the collections; then a bot opens it (the schema must match) and reads
// every row back through the library, with versions that compare_and_set accepts.
import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.storage;
import cbot.storage.roles;
import cbot.storage.database;
import cbot.bot.context;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;

// The script's statements: comment lines dropped, split at ";" ending a line.
std::vector<std::string> statements(const std::filesystem::path& file) {
  std::ifstream in(file);
  std::vector<std::string> out;
  std::string line, cur;
  while (std::getline(in, line)) {
    auto first = line.find_first_not_of(' ');
    if (first == std::string::npos || line.compare(first, 2, "--") == 0) continue;
    cur += line + "\n";
    if (line.ends_with(';')) {
      cur.pop_back();
      cur.pop_back();
      out.push_back(std::move(cur));
      cur.clear();
    }
  }
  return out;
}

int main() {
  auto script = std::filesystem::path(__FILE__).parent_path().parent_path() / "tools" / "migrate_cbot_kv.sql";
  auto file = std::filesystem::temp_directory_path() / std::format("cbot-migrate-{}.db", std::random_device{}());
  auto wipe = [&] {
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
  };
  wipe();
  auto url = "sqlite:" + file.string();
  auto in_an_hour_s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() + 3600;
  {  // the old layout, written as the old code wrote it
    cbot::event_loop loop;
    auto role = loop.run(storage::open_role(url));
    auto& sql = *role.sql();
    (void)loop.run(sql.query("CREATE TABLE cbot_kv(key TEXT PRIMARY KEY, value TEXT NOT NULL, expires_at BIGINT)"));
    std::vector<std::tuple<std::string, std::string, std::optional<std::int64_t>>> rows{
        {"fsm:5:7", R"({"state":"signup.name","data":{"n":1}})", std::nullopt},
        {"btn:00ff", R"("stored")", std::nullopt},
        {"job:j1", R"({"type":"remind","payload":{"x":1},"run_at":123})", std::nullopt},
        {"user:7:profile", R"({"name":"Ann"})", std::nullopt},
        {"chat:-100:shop::settings", R"({"on":true})", std::nullopt},
        {"stats:messages", "42", std::nullopt},
        {"temp:x", "1", in_an_hour_s}};  // an expiry in seconds (the oldest layout)
    for (auto& [k, v, e] : rows) {
      std::vector<storage::sql_value> params{k, v};
      params.push_back(e ? storage::sql_value(*e) : storage::sql_value());
      (void)loop.run(sql.query("INSERT INTO cbot_kv(key, value, expires_at) VALUES(?, ?, ?)", std::move(params)));
    }
    auto steps = statements(script);
    expect(steps.size() > 5, std::format("the script has its statements ({})", steps.size()));
    for (auto& s : steps) (void)loop.run(sql.query(s));
  }
  {
    testing::fake_bot bot({.storage = url});  // opens every collection: their tables must match
    auto& d = bot.data();
    auto f = bot.run(d.fsm->get({5, 7}));
    expect(f && f->state == "signup.name" && f->data.text == R"({"n":1})", "fsm:<chat>:<user> -> cbot_fsm");
    expect(bot.run(d.buttons->get("00ff")) == "stored", "btn:<hex> -> cbot_buttons");
    auto j = bot.run(d.jobs->get("j1"));
    expect(j && j->type == "remind" && j->run_at == 123, "job:<id> -> cbot_jobs");
    auto u = bot.run(d.user_data->get({"profile", 7}));
    expect(u && u->text == R"({"name":"Ann"})", "user:<id>:<type> -> cbot_user_data");
    auto c = bot.run(d.chat_data->get({"shop::settings", -100}));
    expect(c && c->text == R"({"on":true})", "chat:<id>:<type> (a type with ::) -> cbot_chat_data");
    auto& db = bot.db();
    auto n = bot.run(db.get_versioned<std::int64_t>("stats:messages"));
    expect(n && n->value == 42 && n->version == 1, "other keys -> cbot_kv, version 1");
    expect(bot.run(db.compare_and_set("stats:messages", n ? n->version : 0, std::int64_t{43})), "compare_and_set on a moved row");
    expect(bot.run(db.incr("stats:messages")) == 44, "incr on a moved counter");
    expect(bot.run(db.get<int>("temp:x")) == 1, "an expiry in seconds became milliseconds (still alive)");
  }
  wipe();
  return finish();
}
