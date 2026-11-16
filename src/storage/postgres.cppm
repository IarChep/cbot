export module cbot.storage.postgres;
import std;
import cbot.net;
import cbot.storage;

export namespace cbot::storage {

// PostgreSQL through libpq: both interfaces; KV lives in table cbot_kv(key, value).
// libpq is blocking, so every statement runs on the thread pool; an async mutex keeps statements
// (and whole transactions) on the single connection from interleaving. `?` placeholders are
// rewritten to $1, $2, ... (not inside quotes). A broken connection is reset before the next call.
class postgres final : public kv_store, public sql_database {
 public:
  struct impl;
  explicit postgres(std::unique_ptr<impl> p);
  ~postgres() override;

  net::task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override;
  net::task<void> transaction(std::move_only_function<net::task<void>(sql_database&)> body) override;

  net::task<std::optional<std::string>> get(std::string key) override;
  net::task<void> set(std::string key, std::string json) override;
  net::task<bool> remove(std::string key) override;
  net::task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) override;

 private:
  struct tx_view;
  net::task<sql_result> run(std::string sql, std::vector<sql_value> params);
  net::task<sql_result> locked(std::string sql, std::vector<sql_value> params);

  std::unique_ptr<impl> p_;
  net::async_mutex mtx_;
};

// conninfo: "host=... port=... user=... dbname=... password=..." or a postgresql:// URL.
net::task<std::shared_ptr<postgres>> open_postgres(std::string conninfo);

// "?" -> "$n" outside '...' and "..." literals (exposed for tests).
std::string to_dollar_params(std::string_view sql);

}  // namespace cbot::storage
