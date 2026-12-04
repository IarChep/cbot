import std;
import cbot.error;
import cbot.config;
import cbot.testing;

using namespace cbot;

struct my_config : config {
  std::int64_t admin = 0;
};

// Environment for tests: only what the map says.
auto env_of(std::map<std::string, std::string, std::less<>> vars) {
  return [vars = std::move(vars)](std::string_view name) -> std::optional<std::string> {
    auto it = vars.find(name);
    return it == vars.end() ? std::nullopt : std::optional(it->second);
  };
}

std::string read(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}

int main() {
  auto token = env_of({{"CBOT_TOKEN", "T"}});
  auto none = env_of({});
  {
    auto example = read(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "bot" /
                        "config.example.json");
    expect(!example.empty(), "bot/config.example.json exists");
    auto c = parse_config(example, token);
    expect(c.token == "T" && c.mode == run_mode::polling && storage_roles(c).at("default") == "sqlite:cbot.db", "loads the example");
    expect(c.webhook.listen_host == "127.0.0.1" && c.webhook.listen_port == 8080, "webhook defaults");
  }
  expect(parse_config(R"({"token":"A"})", token).token == "T", "CBOT_TOKEN wins");
  expect(parse_config(R"({"token":"A"})", none).token == "A", "file token without env");
  auto all_defaults = parse_config("{}", token);
#ifdef CBOT_WITH_SQLITE
  constexpr std::string_view default_storage = "sqlite:cbot.db";  // storage spec 7.1: survives a restart
#else
  constexpr std::string_view default_storage = "memory";
#endif
  expect(all_defaults.log_level == "info" && storage_roles(all_defaults).at("default") == default_storage &&
             all_defaults.dialog_timeout_s == 600,
         "every field optional; storage survives a restart by default");
  expect(storage_roles(parse_config(R"({"storage":"sqlite:a.db"})", env_of({{"CBOT_TOKEN", "T"}, {"CBOT_STORAGE", "redis://h"}})))
                 .at("default") == "redis://h",
         "CBOT_STORAGE wins");
  auto mine = parse_config<my_config>(R"({"token":"A","admin":42})", none);
  expect(mine.admin == 42 && mine.token == "A", "derived config reads its own fields");

  auto fails = [](std::string_view json, auto env, std::string_view contains) {
    try {
      parse_config(json, env);
    } catch (const config_error& e) {
      return std::string_view(e.what()).contains(contains);
    }
    return false;
  };
  expect(fails(R"({"token":""})", none, "no bot token"), "missing token");
  expect(fails(R"({"mode":"webhook"})", token, "webhook"), "webhook needs an https url");
  expect(fails(R"({"mode":"push"})", token, "mode"), "bad mode");
  expect(fails(R"({"storage":{"kind":"memory"}})", token, "storage"), "old storage section -> error naming storage");
  expect(fails(R"({"log_level":"loud"})", token, "log_level"), "bad log level");
  expect(fails(R"({"parse_mode":"BBCode"})", token, "parse_mode"), "bad parse mode");
  expect(fails(R"({"dialog_timeout_s":-1})", token, "dialog_timeout_s"), "negative dialog timeout");
  expect(fails("not json", token, "config"), "not json");
  expect(all_defaults.blocking_threads == 0, "blocking_threads: 0 (auto) by default");
  expect(fails(R"({"blocking_threads":-1})", token, "blocking_threads"), "negative blocking_threads");
  expect(all_defaults.idle_poll_us == 20, "idle_poll_us: 20 by default");
  expect(fails(R"({"idle_poll_us":-1})", token, "idle_poll_us"), "negative idle_poll_us");
  expect(all_defaults.callback_alphabet == "utf8" && all_defaults.button_secret.empty(), "buttons: utf8, no secret by default");
  expect(fails(R"({"callback_alphabet":"base64"})", token, "callback_alphabet"), "unknown callback_alphabet");
  expect(all_defaults.help_command == "help", "an automatic /help by default");
  expect(parse_config("{}", env_of({{"CBOT_TOKEN", "T"}, {"CBOT_BUTTON_SECRET", "k"}})).button_secret == "k",
         "CBOT_BUTTON_SECRET");

  // ---- storage roles and collections (plan task 14) ----
  {
    auto r = storage_roles(parse_config(R"({"storage":"sqlite:a.db"})", token));
    expect(r.size() == 3 && r.at("default") == "sqlite:a.db" && r.at("cache") == "memory" && r.at("persistent") == "sqlite:a.db",
           "storage roles: a string is the default role; cache = memory, persistent = default");
    auto o = storage_roles(parse_config(
        R"({"storage":{"default":"postgres://h/db","cache":"redis://h","persistent":"default","analytics":"mysql://h/s"}})", token));
    expect(o.at("default") == "postgres://h/db" && o.at("persistent") == "postgres://h/db" && o.at("cache") == "redis://h" &&
               o.at("analytics") == "mysql://h/s",
           "storage roles: an object; a role naming another role gets its URL");
    auto e = storage_roles(parse_config(R"({"storage":{"default":"sqlite:x.db","cache":"redis://h"}})",
                                        env_of({{"CBOT_TOKEN", "T"}, {"CBOT_STORAGE", "memory"}})));
    expect(e.at("default") == "memory" && e.at("cache") == "redis://h", "CBOT_STORAGE sets the default role of an object");
  }
  expect(fails(R"({"storage":{"default":"a","a":"b","b":"a"}})", token, "default -> a -> b -> a"), "storage roles: a cycle, with its chain");
  expect(fails(R"({"storage":{"default":"nope"}})", token, "storage.default: no role \"nope\""), "storage roles: a reference to no role");
  expect(fails(R"({"storage":{"cache":"redis://h"}})", token, "no \"default\" role"), "storage roles: no default");
  expect(fails(R"({"threads":4,"storage":{"default":"memory","cache":"sqlite::memory:"}})", token, "storage.cache"),
         "storage roles: sqlite::memory: with several threads, for any role");
  {
    auto c = parse_config(R"({"storage":{"default":"sqlite:a.db","cache":"redis://h"},
      "collections":{"fsm":{"role":"cache"},"users":{"table":"bot_users","schema":"validate","ttl_s":60}}})", token);
    expect(c.collections.at("fsm").role == "cache" && c.collections.at("users").table == "bot_users" &&
               c.collections.at("users").schema == "validate" && c.collections.at("users").ttl_s == 60,
           "collections: role, table, schema, ttl");
  }
  expect(fails(R"({"collections":{"fsm":{"role":"nope"}}})", token, "collections.fsm.role: no storage role \"nope\""),
         "collections: an unknown role");
  expect(fails(R"({"collections":{"users":{"schema":"drop"}}})", token, "collections.users.schema"), "collections: a bad schema mode");
  {
    std::vector<std::string> schemes{"memory", "redis", "sqlite"};
    std::map<std::string, std::string> roles{{"default", "sqlite:a.db"}, {"cache", "redls://h"}};
    std::string what;
    try {
      check_role_schemes(roles, schemes);
    } catch (const config_error& x) {
      what = x.what();
    }
    expect(what.contains("storage.cache: unknown scheme \"redls\" (expected: memory, redis, sqlite)"),
           "check_role_schemes: a typo in a scheme, at start: " + what);
  }
  // ---- tiered (plan task 19): its parts name roles, the provider gets their URLs ----
  {
    auto t = storage_roles(parse_config(
        R"({"storage":{"default":"sqlite:a+b.db","fast":"memory","cache":"tiered:fast+default?ttl=60"}})", token));
    expect(t.at("cache") == "tiered:memory+sqlite:a%2Bb.db?ttl=60", "tiered: role names become URLs, '+' escaped: " + t.at("cache"));
    auto u = storage_roles(parse_config(R"({"storage":{"default":"sqlite:a.db","cache":"tiered:memory+default"}})", token));
    expect(u.at("cache") == "tiered:memory+sqlite:a.db", "tiered: a part may be a URL");
    std::vector<std::string> schemes{"memory", "sqlite", "tiered"};
    std::string what;
    try {
      check_role_schemes({{"default", "sqlite:a.db"}, {"cache", "tiered:memroy+sqlite:a.db"}}, schemes);
    } catch (const config_error& x) {
      what = x.what();
    }
    expect(what.contains("storage.cache: unknown scheme \"memroy\""), "tiered: a typo in a part's scheme, at start: " + what);
  }
  expect(fails(R"({"storage":{"default":"sqlite:a.db","cache":"tiered:nope+default"}})", token, "storage.cache: tiered: no role \"nope\""),
         "tiered: a part naming no role");
  expect(fails(R"({"storage":{"default":"sqlite:a.db","t":"tiered:memory+default","cache":"tiered:t+default"}})", token,
               "tiered over tiered"),
         "tiered: over another tiered role");

  expect(read_config_file("does-not-exist.json", token) == "{}", "missing file + CBOT_TOKEN -> defaults");
  expect_throws<config_error>([&] { read_config_file("does-not-exist.json", none); }, "missing file, no token");
  return finish();
}
