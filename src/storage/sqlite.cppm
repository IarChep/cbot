module;
#include <sqlite3.h>
export module cbot.storage.sqlite;
import std;
import cbot.error;
import cbot.net;
import cbot.storage;

export namespace cbot::storage {

// SQLite adapter: both interfaces; KV lives in table kv(key, value).
// The driver is blocking, so every statement runs on the thread pool; an async mutex keeps
// statements (and whole transactions) from interleaving.
class sqlite_db final : public kv_store, public sql_database {
 public:
  explicit sqlite_db(const std::filesystem::path& path);

  net::task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override;
  net::task<void> transaction(std::move_only_function<net::task<void>(sql_database&)> body) override;

  net::task<std::optional<std::string>> get(std::string key) override;
  net::task<void> set(std::string key, std::string json) override;
  net::task<bool> remove(std::string key) override;
  net::task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) override;

 private:
  struct db_close {
    void operator()(sqlite3* d) const noexcept { sqlite3_close_v2(d); }
  };
  // Statements issued inside transaction(): the mutex is already held.
  struct tx_view final : sql_database {
    sqlite_db& db;
    explicit tx_view(sqlite_db& d) : db(d) {}
    net::task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override {
      return db.run(std::move(sql), std::move(params));
    }
    net::task<void> transaction(std::move_only_function<net::task<void>(sql_database&)>) override {
      throw storage_error("sqlite: nested transactions are not supported");
    }
  };

  net::task<sql_result> run(std::string sql, std::vector<sql_value> params);  // on the pool, no locking
  net::task<sql_result> locked(std::string sql, std::vector<sql_value> params);
  sql_result exec(const std::string& sql, const std::vector<sql_value>& params);

  std::unique_ptr<sqlite3, db_close> db_;
  net::async_mutex mtx_;
};

std::shared_ptr<sqlite_db> open_sqlite(const std::filesystem::path& path);

}  // namespace cbot::storage
