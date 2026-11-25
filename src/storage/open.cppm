export module cbot.storage.open;
import std;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.providers.redis;

export namespace cbot::storage {

// A storage URL: scheme://[user[:password]@]host[:port][/path][?k=v&...], or the short forms
// `memory`, `sqlite:<path>`, `tiered:<role>+<role>`. user, password, path and query values are
// percent-decoded. `text` is the URL as given (it may hold a password: never log it).
struct url {
  std::string scheme, user, password, host;
  std::uint16_t port = 0;
  std::string path;
  std::map<std::string, std::string> query;
  std::string text;
};
// Throws config_error naming the part that is wrong, never the URL itself.
url parse_url(std::string_view text);

// What a scheme opens: KV, SQL or both (spec E.1).
struct provider {
  std::shared_ptr<kv_store> kv;
  std::shared_ptr<sql_database> sql;
};
using provider_factory = std::function<task<provider>(const url&)>;

// Adds a scheme (before the shards start; the factory runs on every shard, which gets its own
// connections). A scheme registered twice throws std::logic_error.
void register_scheme(std::string scheme, provider_factory f);
// Built-in schemes of this binary (memory, sqlite, postgres, postgresql, redis, ...) and registered ones.
std::vector<std::string> storage_schemes();
// An unknown scheme throws config_error listing the available ones.
task<provider> open_provider(std::string_view url);

// open_provider as a database:
//   memory                                   SQLite ":memory:" when SQLite is built in, else a map (KV only)
//   sqlite:<path>                            SQLite file
//   postgres://... | postgresql://...        PostgreSQL (the whole string goes to libpq)
//   redis://[:password@]host[:port][/db][?prefix=p]
task<database> open_storage(std::string url);

// redis://[:password@]host[:port][/db][?prefix=p]; throws config_error.
redis_config parse_redis_url(std::string_view url);

}  // namespace cbot::storage
