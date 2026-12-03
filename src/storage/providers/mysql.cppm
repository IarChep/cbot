export module cbot.storage.providers.mysql;
import std;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {

namespace detail {
class mysql_core;  // one MariaDB Connector/C connection (mysql.cpp)
}

struct mysql_settings {
  std::string host;  // a name is resolved by us (net::resolve): Connector/C would block the shard
  std::uint16_t port = 3306;
  std::string user, password, database;
  // TLS with the server's certificate and host name verified: the blocking API on the offload pool
  // (non-blocking TLS: MariaDB CONC-594). ssl_ca: the CA file; empty — the system's.
  bool ssl = false;
  std::string ssl_ca;
};

// One connection of the mysql provider: prepared statements (`?` native), the non-blocking
// Connector/C API in the event loop. Error classes: broken before sending — unavailable; after —
// unknown_outcome; duplicate key / foreign key / NOT NULL — constraint, deadlock — conflict, lock
// wait — timeout, syntax / unknown table or column / bad value — invalid.
class mysql_connection {
 public:
  explicit mysql_connection(std::unique_ptr<detail::mysql_core> c) noexcept;
  mysql_connection(mysql_connection&&) noexcept;
  mysql_connection& operator=(mysql_connection&&) noexcept;
  ~mysql_connection();

  op<sql_result> exec(statement_ref s, std::span<const sql_value> params);
  op<void> reset();  // reconnects

 private:
  std::unique_ptr<detail::mysql_core> c_;
};

// mysql://user[:password]@host[:port]/database[?ssl=1[&ssl_ca=<file>]]  (also mariadb://)
struct mysql_provider {
  static constexpr sql_dialect dialect{
      .name = "mysql",
      .placeholders = sql_dialect::placeholder_style::question,
      .upsert = sql_dialect::upsert_style::on_duplicate_key,
      .returning = false,
      .quote = '`',
      .int_type = "BIGINT",
      .real_type = "DOUBLE",
      .text_type = "LONGTEXT",
      // keys compare byte by byte (the default collation ignores case)
      .key_text_type = "VARCHAR(255) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin",
      .prefix_match = "LEFT({col}, CHAR_LENGTH({arg})) = {arg}",
      .begin = "START TRANSACTION",
      .supports_pipeline = false,
      .lock_suffix = " FOR UPDATE",
      .columns_query =
          "SELECT column_name, data_type, CASE WHEN is_nullable = 'YES' THEN 1 ELSE 0 END, "
          "CASE WHEN column_key = 'PRI' THEN 1 ELSE 0 END FROM information_schema.columns "
          "WHERE table_schema = DATABASE() AND table_name = ? ORDER BY ordinal_position",
      .alter_column = "ALTER TABLE {t} MODIFY {c} {type} {null}",
  };
  using connection = mysql_connection;

  mysql_settings options;

  op<connection> connect();
  static task<mysql_provider> open(const url& u);
};

}  // namespace cbot::storage
