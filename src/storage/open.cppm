export module cbot.storage.open;
import std;
import cbot.net;
import cbot.storage.database;
import cbot.storage.redis;

export namespace cbot::storage {

// Opens storage from a URL:
//   memory                                   SQLite ":memory:" when SQLite is built in, else a map (KV only)
//   sqlite:<path>                            SQLite file
//   postgres://... | postgresql://...        PostgreSQL (the whole string goes to libpq)
//   redis://[:password@]host[:port][/db][?prefix=p]
// A kind missing from this build throws config_error listing the available ones.
net::task<database> open_storage(std::string url);

// Kinds built into this binary, e.g. {"memory", "sqlite", "postgres", "redis"}.
std::vector<std::string_view> storage_kinds();

// redis://[:password@]host[:port][/db][?prefix=p]; throws config_error.
redis_config parse_redis_url(std::string_view url);

}  // namespace cbot::storage
