export module cbot.config;
import std;
import cbot.error;
import cbot.json;
import cbot.tg.updates;

export namespace cbot {

enum class run_mode { polling, webhook };

// config.json; every field is optional. Environment variables win over the file, so a file can be
// shared without secrets. Add your own fields by deriving: struct my : cbot::config { std::int64_t admin = 0; };
struct config {
  std::string token = {};                   // or CBOT_TOKEN
  run_mode mode = run_mode::polling;
  tg::webhook_config webhook = {};
  std::string storage = "memory";           // memory | sqlite:<path> | postgres://... | redis://...; or CBOT_STORAGE
  std::string parse_mode = {};              // "", "HTML", "Markdown", "MarkdownV2": default for every send
  int dialog_timeout_s = 600;               // ask() and FSM states; 0 = never expire
  int handler_timeout_s = 60;               // active time of one handler (not ask() waits); 0 = no limit
  std::string log_level = "info";           // debug | info | warn | error
  std::string ca_file = {};                 // TLS roots; empty = the platform's
  // Shards (threads with a chat pinned to each): "auto" = one per CPU, or a number 1..256.
  std::variant<std::string, std::int64_t> threads = std::string("auto");
  bool pin_threads = false;                 // pin shard i to CPU i
  int blocking_threads = 0;                 // one pool for blocking work (DB drivers, DNS) of all shards; 0 = auto
  int idle_poll_us = 20;                    // a shard polls for messages this long before sleeping; 0 = never
  std::string callback_alphabet = "utf8";   // typed buttons: utf8 (459 bits) | ascii (448) | printable (420, readable)
  std::string button_secret = {};           // key of [[=cbot::signed_button]] types; or CBOT_BUTTON_SECRET
  std::string help_command = "help";        // the automatic /help (spec I.1); "" = none; a command of yours wins
  json::raw_json modules = {};              // {"<module>": {<its config>, "enabled": false?}, ...}
};

// config::threads as a number (validate() has checked it).
std::size_t thread_count(const config& c);

// Throws config_error with a readable message.
void validate(const config& c);

std::optional<std::string> env_var(std::string_view name);

// The file's text; "{}" when it does not exist but CBOT_TOKEN is set; else config_error naming the path.
std::string read_config_file(const std::filesystem::path& path,
                             const std::function<std::optional<std::string>(std::string_view)>& env);

template <std::derived_from<config> T = config>
T parse_config(std::string_view json_text, const std::function<std::optional<std::string>(std::string_view)>& env) {
  auto parsed = json::parse<T>(json_text);
  if (!parsed) throw config_error(std::format("config: {}", parsed.error()));
  T c = std::move(*parsed);
  if (auto t = env("CBOT_TOKEN"); t && !t->empty()) c.token = *t;
  if (auto s = env("CBOT_STORAGE"); s && !s->empty()) c.storage = *s;
  if (auto s = env("CBOT_BUTTON_SECRET"); s && !s->empty()) c.button_secret = *s;
  validate(c);
  return c;
}

template <std::derived_from<config> T = config>
T load_config(const std::filesystem::path& path = "config.json") {
  return parse_config<T>(read_config_file(path, env_var), env_var);
}

}  // namespace cbot
