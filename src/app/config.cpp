module cbot.config;
import std;
import cbot.error;
import cbot.log;
import cbot.json;
import cbot.storage;

namespace cbot {

namespace {
std::string one_of(std::span<const char* const> names) {
  std::string out;
  for (auto* n : names) out += (out.empty() ? "" : ", ") + std::string(*n ? n : "\"\"");
  return out;
}
std::string joined(const std::vector<std::string>& problems) {
  if (problems.size() == 1) return "config: " + problems[0];
  std::string out = std::format("config: {} problems:", problems.size());
  for (auto& p : problems) out += "\n  " + p;
  return out;
}
}  // namespace

std::vector<std::string> config_problems(const config& c) {
  std::vector<std::string> out;
  auto bad = [&]<class... A>(std::format_string<A...> f, A&&... a) { out.push_back(std::format(f, std::forward<A>(a)...)); };
  if (c.token.empty()) bad("token: no bot token (set CBOT_TOKEN or \"token\")");
  if (c.mode == run_mode::webhook && !c.webhook.url.starts_with("https://"))
    bad("webhook.url: webhook mode needs the public https:// address");
  static constexpr std::array levels{"debug", "info", "warn", "error"};
  if (!std::ranges::contains(levels, std::string_view(c.log_level)))
    bad("log_level: \"{}\" (expected one of {})", c.log_level, one_of(levels));
  static constexpr std::array modes{"", "HTML", "Markdown", "MarkdownV2"};
  if (!std::ranges::contains(modes, std::string_view(c.parse_mode)))
    bad("parse_mode: \"{}\" (expected one of {})", c.parse_mode, one_of(modes));
  if (c.dialog_timeout_s < 0) bad("dialog_timeout_s: {} (expected 0 = never, or more)", c.dialog_timeout_s);
  if (c.handler_timeout_s < 0) bad("handler_timeout_s: {} (expected 0 = no limit, or more)", c.handler_timeout_s);
  if (auto* s = std::get_if<std::string>(&c.threads); s && *s != "auto")
    bad("threads: \"{}\" (expected \"auto\" or a number 1..256)", *s);
  if (auto* n = std::get_if<std::int64_t>(&c.threads); n && (*n < 1 || *n > 256))
    bad("threads: {} (expected \"auto\" or a number 1..256)", *n);
  if (c.blocking_threads < 0 || c.blocking_threads > 1024)
    bad("blocking_threads: {} is out of range 0..1024 (0 = auto)", c.blocking_threads);
  if (c.idle_poll_us < 0 || c.idle_poll_us > 10'000) bad("idle_poll_us: {} is out of range 0..10000", c.idle_poll_us);
  static constexpr std::array alphabets{"utf8", "ascii", "printable"};
  if (!std::ranges::contains(alphabets, std::string_view(c.callback_alphabet)))
    bad("callback_alphabet: \"{}\" (expected one of {})", c.callback_alphabet, one_of(alphabets));
  std::map<std::string, std::string> roles;
  try {
    roles = storage_roles(c);
  } catch (const config_error& e) {
    std::string_view what = e.what();
    if (what.starts_with("config: ")) what.remove_prefix(8);
    out.emplace_back(what);
  }
  for (auto& [role, url] : roles)
    if (thread_count(c) > 1 && (url.starts_with("sqlite::memory:") || url == "sqlite:"))
      bad("storage.{}: sqlite::memory: is one connection's database; use threads 1 or a file", role);
  static constexpr std::array schema_modes{"create", "validate", "off"};
  for (auto& [name, col] : c.collections) {
    if (col.role && !roles.empty() && !roles.contains(*col.role))
      bad("collections.{}.role: no storage role \"{}\"", name, *col.role);
    if (col.schema && !std::ranges::contains(schema_modes, std::string_view(*col.schema)))
      bad("collections.{}.schema: expected one of {} (got \"{}\")", name, one_of(schema_modes), *col.schema);
    if (col.ttl_s && *col.ttl_s < 0) bad("collections.{}.ttl_s: {} (expected 0 or more)", name, *col.ttl_s);
  }
  return out;
}

void validate(const config& c) {
  if (auto problems = config_problems(c); !problems.empty()) throw config_error(joined(problems));
}

prepared_config prepare_config(std::string_view json_text, const env_source& env) {
  prepared_config p{std::string(json_text), {}};
  std::vector<std::string> names = env.names ? env.names() : std::vector<std::string>{};
  std::map<std::string, std::string, std::less<>> alias;  // CBOT__ name -> the old variable it reads
  auto old = [&](std::string_view was, std::string_view now) {
    if (!env.get || std::ranges::contains(names, now)) return;
    if (auto v = env.get(was); v && !v->empty()) {
      alias.emplace(now, was);
      names.emplace_back(now);
    }
  };
  old("CBOT_TOKEN", "CBOT__TOKEN");
  old("CBOT_STORAGE", "CBOT__STORAGE__DEFAULT");
  old("CBOT_BUTTON_SECRET", "CBOT__BUTTON_SECRET");
  p.env.get = [get = env.get, alias](std::string_view n) -> std::optional<std::string> {
    if (auto it = alias.find(n); it != alias.end()) return get(it->second);
    return get ? get(n) : std::nullopt;
  };
  p.env.names = [names] { return names; };
  // a role set by the environment needs the roles object: one URL (or none) becomes its default role
  if (std::ranges::none_of(names, [](auto& n) { return n.starts_with("CBOT__STORAGE__"); })) return p;
  auto ms = json::members(p.json);
  if (!ms) return p;  // check_config reports it
  auto it = std::ranges::find_if(*ms, [](auto& kv) { return kv.first == "storage"; });
  if (it == ms->end())
    ms->emplace_back("storage", json::serialize(std::get<std::string>(config{}.storage)));
  else if (!it->second.starts_with('"'))
    return p;  // an object already (or something check_config rejects)
  std::string out = "{";
  for (auto& [k, v] : *ms) {
    if (out.size() > 1) out += ',';
    out += json::serialize(k) + ':' + (k == "storage" ? "{\"default\":" + v + "}" : v);
  }
  p.json = out + "}";
  return p;
}

void finish_config(const config& c, std::vector<std::string> errors, const std::vector<std::string>& unknown) {
  for (auto& p : config_problems(c)) errors.push_back(std::move(p));
  if (c.strict_config)
    for (auto& k : unknown) errors.push_back(k + ": unknown key");
  if (!errors.empty()) throw config_error(joined(errors));
  if (!unknown.empty()) {
    std::string list;
    for (auto& k : unknown) list += (list.empty() ? "" : ", ") + k;
    log::warn("config: unknown key(s) {} (a typo? \"strict_config\": true makes them errors)", list);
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
