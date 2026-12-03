export module cbot.storage.providers.sqlite;
import std;
import cbot.core;
import cbot.storage;
export import cbot.storage.sql_store;

export namespace cbot::storage {

namespace detail {
struct sqlite_db;  // one sqlite3 connection with its statement cache (sqlite.cpp)
}

// One connection of the sqlite provider: statements run on the offload pool (SQLite has no
// asynchronous API), prepared once per connection and reused.
class sqlite_connection {
 public:
  explicit sqlite_connection(std::unique_ptr<detail::sqlite_db> db) noexcept;
  sqlite_connection(sqlite_connection&&) noexcept;
  sqlite_connection& operator=(sqlite_connection&&) noexcept;
  ~sqlite_connection();

  op<sql_result> exec(statement_ref s, std::span<const sql_value> params);
  op<void> reset();  // rolls back a transaction left open by a stopped body

 private:
  std::unique_ptr<detail::sqlite_db> db_;
};

// sqlite:<path>[?sync=normal|full]  (sqlite::memory: — one connection's database: pool 1 only)
// WAL; synchronous=NORMAL survives a crash of the process, FULL also one of the OS or the power.
struct sqlite_provider {
  static constexpr sql_dialect dialect{
      .name = "sqlite",
      .placeholders = sql_dialect::placeholder_style::question,
      .upsert = sql_dialect::upsert_style::on_conflict,
      .returning = true,
      .quote = '"',
      .int_type = "INTEGER",
      .real_type = "REAL",
      .text_type = "TEXT",
      .key_text_type = "TEXT",
      .prefix_match = "substr({col}, 1, length({arg})) = {arg}",
      .columns_query = "SELECT name, type, CASE WHEN \"notnull\" = 0 THEN 1 ELSE 0 END, CASE WHEN pk > 0 THEN 1 ELSE 0 END "
                       "FROM pragma_table_info(?) ORDER BY cid",
  };
  using connection = sqlite_connection;

  std::filesystem::path path;
  bool full_sync = false;

  op<connection> connect();
  static task<sqlite_provider> open(const url& u);
};

// sql_store over SQLite (the KV of today; removed in plan task 17). Opened with WAL,
// synchronous=NORMAL and busy_timeout = default_busy_timeout; a phase-2 `kv` table is renamed to cbot_kv.
task<std::shared_ptr<sql_store>> open_sqlite(std::filesystem::path path);

}  // namespace cbot::storage
