module cbot.storage.open;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.memory;
import cbot.storage.database;
import cbot.storage.redis;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.sqlite;
#endif
#ifdef CBOT_WITH_POSTGRES
import cbot.storage.postgres;
#endif

// The only place that knows which storage backends are compiled in.
namespace cbot::storage {

std::vector<std::string_view> storage_kinds() {
  std::vector<std::string_view> out{"memory"};
#ifdef CBOT_WITH_SQLITE
  out.push_back("sqlite");
#endif
#ifdef CBOT_WITH_POSTGRES
  out.push_back("postgres");
#endif
  out.push_back("redis");
  return out;
}

redis_config parse_redis_url(std::string_view url) {
  // error texts name the part that is wrong, never the URL itself: it may hold a password
  auto bad = [](std::string_view why) { return config_error(std::format("storage redis URL: {}", why)); };
  if (!url.starts_with("redis://")) throw bad("expected redis://");
  auto rest = url.substr(8);
  redis_config c;
  if (auto q = rest.find('?'); q != rest.npos) {
    auto query = rest.substr(q + 1);
    rest = rest.substr(0, q);
    if (!query.starts_with("prefix=")) throw bad("the only option is ?prefix=");
    c.prefix = query.substr(7);
  }
  if (auto at = rest.rfind('@'); at != rest.npos) {
    auto user = rest.substr(0, at);
    rest = rest.substr(at + 1);
    if (auto colon = user.find(':'); colon != user.npos) user = user.substr(colon + 1);
    c.password = user;
  }
  auto number = [&](std::string_view s, auto& out, std::string_view what) {
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    if (s.empty() || ec != std::errc() || p != s.data() + s.size()) throw bad(std::format("bad {}", what));
  };
  if (auto slash = rest.find('/'); slash != rest.npos) {
    if (slash + 1 < rest.size()) number(rest.substr(slash + 1), c.db, "database number");
    rest = rest.substr(0, slash);
  }
  if (auto colon = rest.rfind(':'); colon != rest.npos) {
    number(rest.substr(colon + 1), c.port, "port");
    rest = rest.substr(0, colon);
  }
  if (!rest.empty()) c.host = rest;
  return c;
}

task<database> open_storage(std::string url) {
  if (url == "memory") {
#ifdef CBOT_WITH_SQLITE
    // KV in the in-process store (a partition per shard), SQL in SQLite :memory:. The same at every
    // shard count; other shards reach the SQL with storage::shard_view. KV inside db.tx is not
    // part of the SQL transaction.
    auto s = co_await open_sqlite(":memory:");
    co_return database(make_memory_kv(), s);
#else
    co_return database(make_memory_kv());
#endif
  }
#ifdef CBOT_WITH_SQLITE
  if (url.starts_with("sqlite:")) {
    auto s = co_await open_sqlite(url.substr(7));
    co_return database(s, s);
  }
#endif
#ifdef CBOT_WITH_POSTGRES
  if (url.starts_with("postgres://") || url.starts_with("postgresql://")) {
    auto s = co_await open_postgres(url);
    co_return database(s, s);
  }
#endif
  if (url.starts_with("redis://")) co_return database(open_redis(parse_redis_url(url)));
  std::string kinds;
  for (auto k : storage_kinds()) kinds += kinds.empty() ? std::string(k) : std::format(", {}", k);
  throw config_error(std::format("storage \"{}\" is not available ({})", url.substr(0, url.find(':')), kinds));
}

}  // namespace cbot::storage
