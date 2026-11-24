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
    expect(c.token == "T" && c.mode == run_mode::polling && c.storage == "sqlite:cbot.db", "loads the example");
    expect(c.webhook.listen_host == "127.0.0.1" && c.webhook.listen_port == 8080, "webhook defaults");
  }
  expect(parse_config(R"({"token":"A"})", token).token == "T", "CBOT_TOKEN wins");
  expect(parse_config(R"({"token":"A"})", none).token == "A", "file token without env");
  auto all_defaults = parse_config("{}", token);
  expect(all_defaults.log_level == "info" && all_defaults.storage == "memory" && all_defaults.dialog_timeout_s == 600,
         "every field optional");
  expect(parse_config(R"({"storage":"sqlite:a.db"})", env_of({{"CBOT_TOKEN", "T"}, {"CBOT_STORAGE", "redis://h"}})).storage ==
             "redis://h",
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

  expect(read_config_file("does-not-exist.json", token) == "{}", "missing file + CBOT_TOKEN -> defaults");
  expect_throws<config_error>([&] { read_config_file("does-not-exist.json", none); }, "missing file, no token");
  return finish();
}
