module cbot.storage.open;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.providers.memory;
import cbot.storage.database;
import cbot.storage.providers.redis;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.providers.sqlite;
#endif
#ifdef CBOT_WITH_POSTGRES
import cbot.storage.providers.postgres;
#endif

// The only place that knows which storage backends are compiled in.
namespace cbot::storage {

namespace {

// Error texts name the part that is wrong, never the URL itself: it may hold a password.
config_error bad_url(std::string_view why) { return config_error(std::format("storage URL: {}", why)); }

std::string decode(std::string_view s, std::string_view part) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '%') {
      out += s[i];
      continue;
    }
    unsigned v = 0;
    if (i + 2 >= s.size()) throw bad_url(std::format("bad %-escape in the {}", part));
    auto [p, ec] = std::from_chars(s.data() + i + 1, s.data() + i + 3, v, 16);
    if (ec != std::errc() || p != s.data() + i + 3) throw bad_url(std::format("bad %-escape in the {}", part));
    out += char(v);
    i += 2;
  }
  return out;
}

struct registry {
  std::mutex m;
  std::map<std::string, provider_factory> factories;
};

provider_factory both(auto open) {
  return [open](const url& u) -> task<provider> {
    auto s = co_await open(u);
    co_return provider{.kv = s, .sql = s};
  };
}

registry& schemes() {
  static registry r;
  static const bool built_in = [] {  // once, thread-safe (a function-local static)
    auto& out = r;
    out.factories["memory"] = [](const url&) -> task<provider> {
#ifdef CBOT_WITH_SQLITE
      // KV in the in-process store (a partition per shard), SQL in SQLite :memory:. The same at every
      // shard count; other shards reach the SQL with storage::shard_view. KV inside db.tx is not
      // part of the SQL transaction.
      auto s = co_await open_sqlite(":memory:");
      co_return provider{.kv = make_memory_kv(), .sql = s};
#else
      co_return provider{.kv = make_memory_kv()};
#endif
    };
#ifdef CBOT_WITH_SQLITE
    out.factories["sqlite"] = both([](const url& u) { return open_sqlite(u.path); });
#endif
#ifdef CBOT_WITH_POSTGRES
    out.factories["postgres"] = out.factories["postgresql"] = both([](const url& u) {
      std::size_t pool = 1;
      if (auto it = u.query.find("pool"); it != u.query.end()) {
        auto [p, ec] = std::from_chars(it->second.data(), it->second.data() + it->second.size(), pool);
        if (ec != std::errc() || pool == 0 || pool > 256) throw config_error("storage URL: pool must be 1..256");
      }
      return open_postgres(u.text, pool);
    });
#endif
    out.factories["redis"] = [](const url& u) -> task<provider> {
      co_return provider{.kv = open_redis(parse_redis_url(u.text))};
    };
    return true;
  }();
  (void)built_in;
  return r;
}

}  // namespace

url parse_url(std::string_view text) {
  url u;
  u.text = std::string(text);
  auto sep = text.find("://");
  if (sep == text.npos) {  // memory | sqlite:<path> | tiered:<a>+<b>
    auto colon = text.find(':');
    u.scheme = std::string(text.substr(0, colon));
    if (colon != text.npos) u.path = std::string(text.substr(colon + 1));
    if (u.scheme.empty()) throw bad_url("no scheme");
    return u;
  }
  u.scheme = std::string(text.substr(0, sep));
  if (u.scheme.empty()) throw bad_url("no scheme");
  auto rest = text.substr(sep + 3);
  if (auto q = rest.find('?'); q != rest.npos) {
    for (auto kv : std::views::split(rest.substr(q + 1), '&')) {
      std::string_view item(kv.begin(), kv.end());
      if (item.empty()) continue;
      auto eq = item.find('=');
      u.query[decode(item.substr(0, eq), "query")] = eq == item.npos ? "" : decode(item.substr(eq + 1), "query");
    }
    rest = rest.substr(0, q);
  }
  auto slash = rest.find('/');
  if (slash != rest.npos) {
    u.path = decode(rest.substr(slash + 1), "path");
    rest = rest.substr(0, slash);
  }
  if (auto at = rest.rfind('@'); at != rest.npos) {
    auto info = rest.substr(0, at);
    rest = rest.substr(at + 1);
    auto colon = info.find(':');
    u.user = decode(info.substr(0, colon), "user");
    if (colon != info.npos) u.password = decode(info.substr(colon + 1), "password");
  }
  std::string_view port;
  if (rest.starts_with('[')) {  // [IPv6]:port
    auto close = rest.find(']');
    if (close == rest.npos) throw bad_url("unclosed [ in the host");
    u.host = std::string(rest.substr(1, close - 1));
    auto after = rest.substr(close + 1);
    if (!after.empty() && after[0] != ':') throw bad_url("bad host");
    if (!after.empty()) port = after.substr(1);
  } else {
    auto colon = rest.rfind(':');
    u.host = std::string(rest.substr(0, colon));
    if (colon != rest.npos) port = rest.substr(colon + 1);
  }
  if (!port.empty()) {
    auto [p, ec] = std::from_chars(port.data(), port.data() + port.size(), u.port);
    if (ec != std::errc() || p != port.data() + port.size() || u.port == 0) throw bad_url("bad port");
  }
  return u;
}

redis_config parse_redis_url(std::string_view text) {
  auto u = parse_url(text);
  if (u.scheme != "redis") throw bad_url("expected redis://");
  redis_config c;
  for (auto& [k, v] : u.query) {
    if (k != "prefix") throw bad_url("the only redis option is ?prefix=");
    c.prefix = v;
  }
  c.password = u.password;
  if (!u.path.empty()) {
    auto [p, ec] = std::from_chars(u.path.data(), u.path.data() + u.path.size(), c.db);
    if (ec != std::errc() || p != u.path.data() + u.path.size()) throw bad_url("bad database number");
  }
  if (u.port) c.port = u.port;
  if (!u.host.empty()) c.host = u.host;
  return c;
}

void register_scheme(std::string scheme, provider_factory f) {
  auto& r = schemes();
  std::lock_guard lock(r.m);
  if (!r.factories.try_emplace(scheme, std::move(f)).second)
    throw std::logic_error(std::format("storage scheme \"{}\" is registered twice", scheme));
}

std::vector<std::string> storage_schemes() {
  auto& r = schemes();
  std::lock_guard lock(r.m);
  std::vector<std::string> out;
  for (auto& [name, f] : r.factories) out.push_back(name);
  return out;
}

task<provider> open_provider(std::string_view text) {
  auto u = parse_url(text);
  provider_factory f;
  {
    auto& r = schemes();
    std::lock_guard lock(r.m);
    if (auto it = r.factories.find(u.scheme); it != r.factories.end()) f = it->second;
  }
  if (!f) {
    std::string list;
    for (auto& s : storage_schemes()) list += list.empty() ? s : ", " + s;
    throw config_error(std::format("storage \"{}\" is not available ({})", u.scheme, list));
  }
  auto p = co_await f(u);
  if (!p.kv) throw config_error(std::format("storage \"{}\": the provider gave no KV store", u.scheme));
  co_return p;
}

task<database> open_storage(std::string url) {
  auto p = co_await open_provider(url);
  co_return database(std::move(p.kv), std::move(p.sql));
}

}  // namespace cbot::storage
