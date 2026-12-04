export module cbot.config;
import std;
import cbot.error;
import cbot.json;
import cbot.tg.updates;

export namespace cbot {

enum class run_mode { polling, webhook };

// "collections": {"<name>": {...}} — where and how one collection of data is stored (storage spec 5.2).
struct collection_config {
  std::optional<std::string> role;    // a storage role (default: "default")
  std::optional<std::string> table;   // SQL table (default: cbot_<name>)
  std::optional<std::string> prefix;  // key prefix in key-value stores (default: <name>:)
  std::optional<std::int64_t> ttl_s;  // records expire after this many seconds
  std::optional<std::string> schema;  // create | validate | off (default: create)
};

// config.json; every field is optional. Environment variables win over the file, so a file can be
// shared without secrets. Add your own fields by deriving: struct my : cbot::config { std::int64_t admin = 0; };
struct config {
  std::string token = {};                   // or CBOT_TOKEN
  run_mode mode = run_mode::polling;
  tg::webhook_config webhook = {};
  // Storage roles: one URL (the "default" role), or {"<role>": "<URL or another role>", ...}.
  // URLs: memory | sqlite:<path> | postgres://... | mysql://... | redis://... | a registered scheme.
  // CBOT_STORAGE sets the default role. By default a file next to the bot: data survives a restart
  // (storage spec 7.1); "memory" loses everything and warns at start.
#ifdef CBOT_WITH_SQLITE
  std::variant<std::string, std::map<std::string, std::string>> storage = std::string("sqlite:cbot.db");
#else
  std::variant<std::string, std::map<std::string, std::string>> storage = std::string("memory");
#endif
  std::map<std::string, collection_config> collections = {};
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

// The roles with their final URLs: a role naming another role gets that role's URL; "cache" is
// "memory" and "persistent" is "default" unless given. config_error (with the path) for a cycle, a
// reference to no role, or no "default".
std::map<std::string, std::string> storage_roles(const config& c);

// At start, once every provider is registered: each role's URL scheme must be one of `schemes`.
void check_role_schemes(const std::map<std::string, std::string>& roles, std::span<const std::string> schemes);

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
  if (auto s = env("CBOT_STORAGE"); s && !s->empty()) {
    if (auto* roles = std::get_if<std::map<std::string, std::string>>(&c.storage))
      (*roles)["default"] = *s;
    else
      c.storage = *s;
  }
  if (auto s = env("CBOT_BUTTON_SECRET"); s && !s->empty()) c.button_secret = *s;
  validate(c);
  return c;
}

template <std::derived_from<config> T = config>
T load_config(const std::filesystem::path& path = "config.json") {
  return parse_config<T>(read_config_file(path, env_var), env_var);
}

}  // namespace cbot
