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
