export module cbot.storage.providers.postgres;
import std;
import cbot.core;
export import cbot.storage.sql_store;

export namespace cbot::storage {

// PostgreSQL through libpq: SQL + KV (table cbot_kv), `pool` connections. `?` placeholders are
// rewritten to $1, $2, ... (not inside quotes). On Linux libpq runs non-blocking in the event loop;
// a connection that fails is dropped and the next statement connects again.
// conninfo: "host=... port=... user=... dbname=... password=..." or a postgresql:// URL (its
// ?pool=N is ours and is not passed on to libpq).
task<std::shared_ptr<sql_store>> open_postgres(std::string conninfo, std::size_t pool = 1);

// "?" -> "$n" outside '...' and "..." literals (exposed for tests).
std::string to_dollar_params(std::string_view sql);

}  // namespace cbot::storage
