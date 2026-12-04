// Config checked by reflection (spec I.8): every field read on its own, so every error is reported
// at once with its path ("webhook.listen_port: expected integer"); unknown keys listed (typos); any
// field overridden from the environment by CBOT__A__B; [[=cbot::range]], [[=cbot::required]] and
// [[=cbot::secret]] ("@file:<path>") on fields. Used for cbot::config (and a user's struct deriving
// from it) and for each module's config (path "modules.<name>").
module;
#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif
export module cbot.config.check;
import std;
import cbot.json;
import cbot.boxed;
import cbot.button.annotations;

export namespace cbot {

// Where settings come from besides the file: lookup by name, and every name (for CBOT__ overrides;
// no `names` = no overrides).
struct env_source {
  std::function<std::optional<std::string>(std::string_view)> get;
  std::function<std::vector<std::string>()> names;
};

// The process's environment.
env_source process_env();

template <class T>
struct config_report {
  T value{};
  std::vector<std::string> errors;   // "threads: 0 (expected ...)", "CBOT__NOPE: no setting \"nope\""
  std::vector<std::string> unknown;  // paths of keys no field takes: "log_levle", "webhook.urll"
};

// Reads `json` (an object; "" = none: defaults) into a T field by field, applies CBOT__<PATH>__<FIELD>
// overrides from `env`, then checks the annotations. `path` is where T sits in the whole config
// ("modules.zeta"): it prefixes every reported path and the variables' names.
template <class T>
config_report<T> check_config(std::string_view json, const env_source& env = {}, std::string_view path = {});

}  // namespace cbot

namespace cbot::config_detail {

template <class T> inline constexpr bool is_optional = false;
template <class T> inline constexpr bool is_optional<std::optional<T>> = true;
template <class T> inline constexpr bool is_vector = false;
template <class T> inline constexpr bool is_vector<std::vector<T>> = true;
template <class T> inline constexpr bool is_map = false;
template <class V> inline constexpr bool is_map<std::map<std::string, V>> = true;
template <class T> inline constexpr bool is_variant = false;
template <class... A> inline constexpr bool is_variant<std::variant<A...>> = true;
template <class T> inline constexpr bool has_string = false;  // a variant with a std::string alternative
template <class... A> inline constexpr bool has_string<std::variant<A...>> = (std::same_as<A, std::string> || ...);
template <class T> inline constexpr bool is_nullable = false;  // absent or null: empty (as cbot.json reads it)
template <class T> inline constexpr bool is_nullable<std::optional<T>> = true;
template <class T> inline constexpr bool is_nullable<std::shared_ptr<T>> = true;
template <class T> inline constexpr bool is_nullable<cbot::boxed<T>> = true;

// A struct read field by field (the others are read whole by cbot.json).
template <class T>
concept walkable = std::is_class_v<T> && std::is_aggregate_v<T> && !is_vector<T> && !is_map<T> && !is_optional<T> &&
                   !is_variant<T> && !std::same_as<T, json::raw_json> && !std::is_array_v<T>;

// optional<X> / map<string, X> whose X is walkable, an integer or a string (an && of two traits in
// `if constexpr` would still name F::value_type for every F).
template <class T> inline constexpr bool opt_walkable = false;
template <class T> inline constexpr bool opt_walkable<std::optional<T>> = walkable<T>;
template <class T> inline constexpr bool map_walkable = false;
template <class V> inline constexpr bool map_walkable<std::map<std::string, V>> = walkable<V>;
template <class T> inline constexpr bool opt_integral = false;
template <class T> inline constexpr bool opt_integral<std::optional<T>> = std::integral<T>;
template <class T> inline constexpr bool opt_string = false;
template <> inline constexpr bool opt_string<std::optional<std::string>> = true;

template <class T>
using report = config_report<T>;

inline std::string join(std::string_view path, std::string_view key) {
  return path.empty() ? std::string(key) : std::format("{}.{}", path, key);
}

consteval std::string_view key_of(std::meta::info m) {
  auto n = std::meta::identifier_of(m);
  if (n.ends_with('_')) n.remove_suffix(1);
  return n;
}

template <class T>
consteval auto fields() {
  return std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged()));
}
template <class T>
consteval auto bases() {
  return std::define_static_array(std::meta::bases_of(^^T, std::meta::access_context::unprivileged()));
}
consteval bool has(std::meta::info m, std::meta::info annotation_type) {
  return !std::meta::annotations_of_with_type(m, annotation_type).empty();
}

template <class T>
bool known_key(std::string_view k) {
  bool found = false;
  template for (constexpr auto b : bases<T>()) {
    if (!found) found = known_key<typename[:std::meta::type_of(b):]>(k);
  }
  template for (constexpr auto m : fields<T>()) {
    if (!found) found = k == key_of(m);
  }
  return found;
}

using members_t = std::vector<std::pair<std::string, std::string>>;

template <class T, class R>
void read_struct(std::string_view json, T& out, const std::string& path, R& r);

template <class F, class R>
void read_value(std::string_view raw, F& out, const std::string& path, R& r) {
  if constexpr (walkable<F>) {
    read_struct(raw, out, path, r);
  } else if constexpr (opt_walkable<F>) {
    read_struct(raw, out.emplace(), path, r);
  } else if constexpr (map_walkable<F>) {
    auto ms = json::members(raw);
    if (!ms) {
      r.errors.push_back(std::format("{}: {}", path, ms.error()));
      return;
    }
    for (auto& [k, v] : *ms) read_struct(v, out[k], join(path, k), r);
  } else {
    F tmp{};
    if (auto ok = json::parse_into(raw, tmp, path); !ok)
      r.errors.push_back(std::move(ok.error()));
    else
      out = std::move(tmp);
  }
}

template <class T, class R>
void read_fields(const members_t& ms, T& out, const std::string& path, R& r) {
  template for (constexpr auto b : bases<T>()) {
    read_fields(ms, static_cast<[:std::meta::type_of(b):]&>(out), path, r);
  }
  template for (constexpr auto m : fields<T>()) {
    using F = std::remove_cvref_t<decltype(out.[:m:])>;
    constexpr std::string_view key = key_of(m);
    auto it = std::ranges::find_if(ms, [](auto& kv) { return kv.first == key; });
    auto p = join(path, key);
    if (it == ms.end() || it->second == "null") {
      if constexpr (has(m, ^^cbot::required_t))
        r.errors.push_back(p + ": required");
      else if constexpr (is_nullable<F> || std::same_as<F, json::raw_json>)
        out.[:m:] = F{};
      else if constexpr (!std::meta::has_default_member_initializer(m))
        r.errors.push_back(p + ": missing");
    } else {
      read_value(it->second, out.[:m:], p, r);
    }
  }
}

template <class T, class R>
void read_struct(std::string_view json, T& out, const std::string& path, R& r) {
  auto ms = json::members(json);
  if (!ms) {
    r.errors.push_back(path.empty() ? ms.error() : std::format("{}: {}", path, ms.error()));
    return;
  }
  for (auto& [k, v] : *ms)
    if (!known_key<T>(k)) r.unknown.push_back(join(path, k));
  read_fields(*ms, out, path, r);
}

// ---- CBOT__A__B ----

inline std::string lower(std::string_view s) {
  std::string out(s);
  for (auto& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

struct env_step {
  const std::vector<std::string>& segs;
  std::string_view name;   // the variable
  std::string_view value;  // its text
};

template <class F, class R>
void set_leaf(F& out, const env_step& e, const std::string& path, R& r) {
  if constexpr (std::same_as<F, std::string>) {
    out = std::string(e.value);
  } else if constexpr (opt_string<F>) {
    out = std::string(e.value);
  } else {
    F tmp{};
    auto ok = json::parse_into(e.value, tmp, path);
    if (ok) {
      out = std::move(tmp);
      return;
    }
    if constexpr (has_string<F>) {  // text that is not JSON: the string alternative
      out = std::string(e.value);
      return;
    }
    r.errors.push_back(std::format("{}: {}", e.name, ok.error()));
  }
}

template <class F, class R>
void set_path(F& out, const env_step& e, std::size_t i, const std::string& path, R& r);

template <class T, class R>
bool set_field(T& out, const env_step& e, std::size_t i, const std::string& path, R& r) {
  bool found = false;
  template for (constexpr auto b : bases<T>()) {
    if (!found) found = set_field(static_cast<[:std::meta::type_of(b):]&>(out), e, i, path, r);
  }
  template for (constexpr auto m : fields<T>()) {
    if (!found && lower(key_of(m)) == e.segs[i]) {
      found = true;
      set_path(out.[:m:], e, i + 1, join(path, key_of(m)), r);
    }
  }
  return found;
}

template <class F, class R>
void set_path(F& out, const env_step& e, std::size_t i, const std::string& path, R& r) {
  if (i == e.segs.size()) {
    set_leaf(out, e, path, r);
  } else if constexpr (std::same_as<F, json::raw_json>) {
    // a raw section (modules): its owner checks its own variables (CBOT__MODULES__<NAME>__...)
  } else if constexpr (walkable<F>) {
    if (!set_field(out, e, i, path, r)) r.errors.push_back(std::format("{}: no setting \"{}\"", e.name, join(path, e.segs[i])));
  } else if constexpr (is_map<F>) {
    set_path(out[e.segs[i]], e, i + 1, join(path, e.segs[i]), r);
  } else if constexpr (opt_walkable<F>) {
    if (!out) out.emplace();
    set_path(*out, e, i, path, r);
  } else if constexpr (is_variant<F>) {
    std::visit(
        [&](auto& alt) {
          using A = std::remove_cvref_t<decltype(alt)>;
          if constexpr (walkable<A> || is_map<A>)
            set_path(alt, e, i, path, r);
          else
            r.errors.push_back(std::format("{}: \"{}\" is not an object here", e.name, path));
        },
        out);
  } else {
    r.errors.push_back(std::format("{}: no setting \"{}\"", e.name, join(path, e.segs[i])));
  }
}

template <class T, class R>
void apply_env(T& value, const env_source& env, std::string_view path, R& r) {
  if (!env.names || !env.get) return;
  std::string prefix = "CBOT__";
  for (std::size_t i = 0; i < path.size(); ++i) {
    char c = path[i];
    prefix += c == '.' ? std::string("__") : std::string(1, char(std::toupper(static_cast<unsigned char>(c))));
  }
  if (!path.empty()) prefix += "__";
  for (auto& name : env.names()) {
    if (!name.starts_with(prefix)) continue;
    auto text = env.get(name);
    if (!text) continue;
    std::vector<std::string> segs;
    for (auto part : std::views::split(std::string_view(name).substr(prefix.size()), std::string_view("__")))
      segs.push_back(lower(std::string_view(part)));
    if (std::ranges::any_of(segs, &std::string::empty)) {
      r.errors.push_back(std::format("{}: an empty segment (CBOT__<SECTION>__<FIELD>)", name));
      continue;
    }
    env_step e{segs, name, *text};
    set_path(value, e, 0, std::string(path), r);
  }
}

// ---- annotations, once everything is in place ----

std::optional<std::string> read_secret_file(std::string_view file) {
  std::ifstream f{std::string(file), std::ios::binary};
  if (!f) return std::nullopt;
  std::string s{std::istreambuf_iterator<char>(f), {}};
  if (s.ends_with('\n')) s.pop_back();
  if (s.ends_with('\r')) s.pop_back();
  return s;
}

template <class F, class R>
void check_value(F& v, const std::string& path, R& r);

template <class T, class R>
void check_struct(T& out, const std::string& path, R& r) {
  template for (constexpr auto b : bases<T>()) {
    check_struct(static_cast<[:std::meta::type_of(b):]&>(out), path, r);
  }
  template for (constexpr auto m : fields<T>()) {
    using F = std::remove_cvref_t<decltype(out.[:m:])>;
    auto p = join(path, key_of(m));
    auto& v = out.[:m:];
    if constexpr (has(m, ^^cbot::secret_t)) {
      std::string* s = nullptr;
      if constexpr (std::same_as<F, std::string>) s = &v;
      else if constexpr (opt_string<F>) s = v ? &*v : nullptr;
      if (s && s->starts_with("@file:")) {
        auto file = s->substr(6);
        if (auto text = read_secret_file(file))
          *s = std::move(*text);
        else
          r.errors.push_back(std::format("{}: cannot read the secret file \"{}\"", p, file));
      }
    }
    if constexpr (has(m, ^^cbot::range)) {
      constexpr auto lim = std::meta::extract<cbot::range>(std::meta::annotations_of_with_type(m, ^^cbot::range)[0]);
      auto check = [&](std::int64_t x) {
        if (x < lim.lo || x > lim.hi) r.errors.push_back(std::format("{}: {} is out of range {}..{}", p, x, lim.lo, lim.hi));
      };
      if constexpr (std::integral<F>)
        check(std::int64_t(v));
      else if constexpr (opt_integral<F>) {
        if (v) check(std::int64_t(*v));
      }
    }
    check_value(v, p, r);
  }
}

template <class F, class R>
void check_value(F& v, const std::string& path, R& r) {
  if constexpr (walkable<F>) {
    check_struct(v, path, r);
  } else if constexpr (opt_walkable<F>) {
    if (v) check_struct(*v, path, r);
  } else if constexpr (map_walkable<F>) {
    for (auto& [k, x] : v) check_struct(x, join(path, k), r);
  }
}

}  // namespace cbot::config_detail

namespace cbot {

env_source process_env() {
  return {[](std::string_view name) -> std::optional<std::string> {
            if (const char* v = std::getenv(std::string(name).c_str()); v && *v) return std::string(v);
            return std::nullopt;
          },
          [] {
            std::vector<std::string> out;
#ifdef _WIN32
            char** e = _environ;
#else
            char** e = environ;
#endif
            for (; e && *e; ++e) {
              std::string_view kv(*e);
              if (kv.starts_with("CBOT__")) out.emplace_back(kv.substr(0, kv.find('=')));
            }
            return out;
          }};
}

template <class T>
config_report<T> check_config(std::string_view json, const env_source& env, std::string_view path) {
  config_report<T> r;
  std::string at(path);
  if (!json.empty()) config_detail::read_struct(json, r.value, at, r);
  config_detail::apply_env(r.value, env, path, r);
  config_detail::check_struct(r.value, at, r);
  return r;
}

}  // namespace cbot
