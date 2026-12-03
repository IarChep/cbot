module cbot.config;
import std;
import cbot.error;
import cbot.storage;

namespace cbot {

void validate(const config& c) {
  if (c.token.empty()) throw config_error("config: no bot token (set CBOT_TOKEN or \"token\")");
  if (c.mode == run_mode::webhook && !c.webhook.url.starts_with("https://"))
    throw config_error("config: webhook mode needs webhook.url, the public https:// address");
  static constexpr std::array levels{"debug", "info", "warn", "error"};
  if (!std::ranges::contains(levels, std::string_view(c.log_level)))
    throw config_error(std::format("config: log_level \"{}\" (expected debug, info, warn or error)", c.log_level));
  static constexpr std::array modes{"", "HTML", "Markdown", "MarkdownV2"};
  if (!std::ranges::contains(modes, std::string_view(c.parse_mode)))
    throw config_error(std::format("config: parse_mode \"{}\" (expected HTML, Markdown, MarkdownV2 or empty)", c.parse_mode));
  if (c.dialog_timeout_s < 0) throw config_error("config: dialog_timeout_s must be >= 0");
  if (c.handler_timeout_s < 0) throw config_error("config: handler_timeout_s must be >= 0");
  if (auto* s = std::get_if<std::string>(&c.threads); s && *s != "auto")
    throw config_error(std::format("config: threads \"{}\" (expected \"auto\" or a number 1..256)", *s));
  if (auto* n = std::get_if<std::int64_t>(&c.threads); n && (*n < 1 || *n > 256))
    throw config_error(std::format("config: threads {} (expected \"auto\" or a number 1..256)", *n));
  if (c.blocking_threads < 0 || c.blocking_threads > 1024)
    throw config_error(std::format("config: blocking_threads {} (expected 0 = auto, or 1..1024)", c.blocking_threads));
  if (c.idle_poll_us < 0 || c.idle_poll_us > 10'000)
    throw config_error(std::format("config: idle_poll_us {} (expected 0..10000)", c.idle_poll_us));
  static constexpr std::array alphabets{"utf8", "ascii", "printable"};
  if (!std::ranges::contains(alphabets, std::string_view(c.callback_alphabet)))
    throw config_error(std::format("config: callback_alphabet \"{}\" (expected utf8, ascii or printable)", c.callback_alphabet));
  auto roles = storage_roles(c);
  for (auto& [role, url] : roles)
    if (thread_count(c) > 1 && (url.starts_with("sqlite::memory:") || url == "sqlite:"))
      throw config_error(std::format("config: storage.{}: sqlite::memory: is one connection's database; use threads 1 or a file", role));
  static constexpr std::array schema_modes{"create", "validate", "off"};
  for (auto& [name, col] : c.collections) {
    if (col.role && !roles.contains(*col.role))
      throw config_error(std::format("config: collections.{}.role: no storage role \"{}\"", name, *col.role));
    if (col.schema && !std::ranges::contains(schema_modes, std::string_view(*col.schema)))
      throw config_error(std::format("config: collections.{}.schema \"{}\" (expected create, validate or off)", name, *col.schema));
    if (col.ttl_s && *col.ttl_s < 0) throw config_error(std::format("config: collections.{}.ttl_s must be >= 0", name));
  }
}

namespace {
// A value names another role unless it is a URL (a scheme followed by ':', or "memory").
bool is_url(std::string_view v) { return v == "memory" || v.contains(':'); }
}  // namespace

std::map<std::string, std::string> storage_roles(const config& c) {
  std::map<std::string, std::string> given;
  if (auto* s = std::get_if<std::string>(&c.storage))
    given["default"] = *s;
  else
    given = std::get<std::map<std::string, std::string>>(c.storage);
  if (!given.contains("default")) throw config_error("config: storage: no \"default\" role");
  given.try_emplace("cache", "memory");
  given.try_emplace("persistent", "default");
  std::map<std::string, std::string> out;
  auto resolve = [&](const std::string& role) {
    std::vector<std::string> chain{role};
    for (auto cur = role;;) {
      auto& v = given.at(cur);
      if (is_url(v)) {
        out[role] = v;
        return;
      }
      if (!given.contains(v)) throw config_error(std::format("config: storage.{}: no role \"{}\"", cur, v));
      if (std::ranges::contains(chain, v)) {
        std::string path;
        for (auto& r : chain) path += r + " -> ";
        throw config_error(std::format("config: storage: a cycle: {}{}", path, v));
      }
      chain.push_back(v);
      cur = v;
    }
  };
  resolve("default");  // first: its chain names a cycle from where a reader starts
  for (auto& [role, v] : given) resolve(role);
  // tiered:<a>+<b>: a part that names a role becomes that role's URL (the provider opens URLs)
  for (auto& [role, v] : out) {
    if (!v.starts_with("tiered:")) continue;
    auto body = std::string_view(v).substr(std::string_view("tiered:").size());
    auto q = body.find('?');
    auto query = q == body.npos ? std::string() : std::string(body.substr(q));
    body = body.substr(0, q);
    auto plus = body.find('+');
    if (plus == body.npos) throw config_error(std::format("config: storage.{}: expected tiered:<cache>+<persistent>", role));
    auto part = [&](std::string_view p) {
      auto raw = storage::tiered_unpart(p);
      if (!is_url(raw) && !out.contains(raw)) throw config_error(std::format("config: storage.{}: tiered: no role \"{}\"", role, raw));
      auto u = is_url(raw) ? raw : out.at(raw);
      if (u.starts_with("tiered:")) throw config_error(std::format("config: storage.{}: tiered over tiered (\"{}\")", role, raw));
      return storage::tiered_part(u);
    };
    v = "tiered:" + part(body.substr(0, plus)) + "+" + part(body.substr(plus + 1)) + query;
  }
  return out;
}

void check_role_schemes(const std::map<std::string, std::string>& roles, std::span<const std::string> schemes) {
  auto check = [&](const std::string& role, std::string_view url) {
    auto scheme = url.substr(0, url.find(':'));
    if (std::ranges::contains(schemes, scheme)) return;
    std::string list;
    for (auto& s : schemes) list += (list.empty() ? "" : ", ") + s;
    throw config_error(std::format("config: storage.{}: unknown scheme \"{}\" (expected: {})", role, scheme, list));
  };
  for (auto& [role, url] : roles) {
    check(role, url);
    if (!url.starts_with("tiered:")) continue;  // and both parts (URLs by now, see storage_roles)
    auto body = std::string_view(url).substr(std::string_view("tiered:").size());
    body = body.substr(0, body.find('?'));
    auto plus = body.find('+');
    if (plus == body.npos) continue;  // storage_roles has said so
    check(role, storage::tiered_unpart(body.substr(0, plus)));
    check(role, storage::tiered_unpart(body.substr(plus + 1)));
  }
}

std::size_t thread_count(const config& c) {
  if (auto* n = std::get_if<std::int64_t>(&c.threads)) return std::size_t(*n);
  return std::max(1u, std::thread::hardware_concurrency());
}

std::optional<std::string> env_var(std::string_view name) {
  if (const char* v = std::getenv(std::string(name).c_str()); v && *v) return std::string(v);
  return std::nullopt;
}

std::string read_config_file(const std::filesystem::path& path,
                             const std::function<std::optional<std::string>(std::string_view)>& env) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (env("CBOT_TOKEN")) return "{}";  // everything else has defaults
    throw config_error(std::format("config: cannot open '{}' (and CBOT_TOKEN is not set)", path.string()));
  }
  return std::string{std::istreambuf_iterator<char>(f), {}};
}

}  // namespace cbot
