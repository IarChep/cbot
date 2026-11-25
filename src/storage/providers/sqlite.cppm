export module cbot.storage.providers.sqlite;
import std;
import cbot.core;
export import cbot.storage.sql_store;

export namespace cbot::storage {

// SQLite file (or ":memory:"): SQL + KV. Opened with WAL, synchronous=NORMAL and busy_timeout = default_busy_timeout;
// a phase-2 database's `kv` table is renamed to cbot_kv.
task<std::shared_ptr<sql_store>> open_sqlite(std::filesystem::path path);

}  // namespace cbot::storage
