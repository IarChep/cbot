export module cbot.storage.postgres;
import std;
import cbot.net;
export import cbot.storage.sql_store;

export namespace cbot::storage {

// PostgreSQL through libpq: SQL + KV (table cbot_kv). `?` placeholders are rewritten to $1, $2, ...
// (not inside quotes). A broken connection is reset before the next call.
// conninfo: "host=... port=... user=... dbname=... password=..." or a postgresql:// URL.
net::task<std::shared_ptr<sql_store>> open_postgres(std::string conninfo);

// "?" -> "$n" outside '...' and "..." literals (exposed for tests).
std::string to_dollar_params(std::string_view sql);

}  // namespace cbot::storage
