export module cbot.storage.providers.postgres;
import std;
import cbot.core;
import cbot.storage;
export import cbot.storage.sql_store;

export namespace cbot::storage {

namespace detail {
class pg_core;  // one libpq connection (postgres.cpp)
}

// One connection of the postgres provider. Linux: libpq non-blocking in the event loop; Windows:
// the blocking calls on the offload pool. Error classes: broken before sending — unavailable;
// after — unknown_outcome; SQLSTATE 23* — constraint, 40001/40P01 — conflict, 42* — invalid.
class postgres_connection {
 public:
  explicit postgres_connection(std::unique_ptr<detail::pg_core> c) noexcept;
  postgres_connection(postgres_connection&&) noexcept;
  postgres_connection& operator=(postgres_connection&&) noexcept;
  ~postgres_connection();

  op<sql_result> exec(statement_ref s, std::span<const sql_value> params);
  // Pipeline mode with one sync point: one implicit transaction (all or nothing), results in order.
  op<std::vector<sql_result>> pipeline(std::span<const statement_ref> statements,
                                       std::span<const std::vector<sql_value>> params);
  op<void> reset();  // reconnects

 private:
  std::unique_ptr<detail::pg_core> c_;
};

// postgres://[user[:password]@]host[:port]/db[?libpq options]  (the engine's ?pool is not passed on)
struct postgres_provider {
  static constexpr sql_dialect dialect{
      .name = "postgres",
      .placeholders = sql_dialect::placeholder_style::dollar,
      .upsert = sql_dialect::upsert_style::on_conflict,
      .returning = true,
      .quote = '"',
      .int_type = "BIGINT",
      .real_type = "DOUBLE PRECISION",
      .text_type = "TEXT",
      .key_text_type = "TEXT",
      .prefix_match = "starts_with({col}, {arg})",
      .supports_pipeline = true,
      .order_bytes = " COLLATE \"C\"",
      .lock_suffix = " FOR UPDATE",
      .columns_query =
          "SELECT c.column_name, c.data_type, CASE WHEN c.is_nullable = 'YES' THEN 1 ELSE 0 END, "
          "CASE WHEN EXISTS (SELECT 1 FROM information_schema.table_constraints tc "
          "JOIN information_schema.key_column_usage k ON k.constraint_name = tc.constraint_name "
          "AND k.table_schema = tc.table_schema AND k.table_name = tc.table_name "
          "WHERE tc.constraint_type = 'PRIMARY KEY' AND tc.table_schema = c.table_schema "
          "AND tc.table_name = c.table_name AND k.column_name = c.column_name) THEN 1 ELSE 0 END "
          "FROM information_schema.columns c WHERE c.table_schema = current_schema() AND c.table_name = ? "
          "ORDER BY c.ordinal_position",
      .alter_column = "ALTER TABLE {t} ALTER COLUMN {c} TYPE {type} USING {c}::{type}, ALTER COLUMN {c} {null}",
      .set_not_null = "SET NOT NULL",
      .drop_not_null = "DROP NOT NULL",
  };
  using connection = postgres_connection;

  std::string conninfo;  // for libpq, without ?pool

  op<connection> connect();
  static task<postgres_provider> open(const url& u);
};

// sql_store over PostgreSQL (the KV of today; removed in plan task 17). `?` placeholders are
// rewritten to $1, $2, ... (not inside quotes). conninfo: "host=... port=..." or a postgresql:// URL
// (its ?pool=N is ours and is not passed on to libpq).
task<std::shared_ptr<sql_store>> open_postgres(std::string conninfo, std::size_t pool = 1);

// "?" -> "$n" outside '...' and "..." literals (exposed for tests).
std::string to_dollar_params(std::string_view sql);

}  // namespace cbot::storage
