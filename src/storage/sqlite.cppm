export module cbot.storage.sqlite;
import std;
import cbot.net;
export import cbot.storage.sql_store;

export namespace cbot::storage {

// SQLite file (or ":memory:"): SQL + KV. Opened with WAL, synchronous=NORMAL and a 5 s busy timeout;
// a phase-2 database's `kv` table is renamed to cbot_kv.
net::task<std::shared_ptr<sql_store>> open_sqlite(std::filesystem::path path);

}  // namespace cbot::storage
