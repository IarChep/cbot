export module cbot.storage;
import std;
import cbot.error;
import cbot.core;

// Database-agnostic interfaces. An adapter implements one or both; which adapter is used is a
// runtime choice (config), hence virtual interfaces. Blocking drivers must run on run_blocking.
export namespace cbot::storage {

// Key -> JSON value store (fits Redis, SQL tables, files, ...).
class kv_store {
 public:
  virtual ~kv_store() = default;
  virtual task<std::optional<std::string>> get(std::string key) = 0;  // expired = absent
  // ttl 0 = forever
  virtual task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}) = 0;
  virtual task<bool> remove(std::string key) = 0;  // false if it did not exist
  // sorted by key, expired keys skipped
  virtual task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) = 0;
  // Atomic add; an absent key counts as 0; the value is stored as decimal text. A value that is not
  // an integer throws storage_error.
  virtual task<std::int64_t> incr(std::string key, std::int64_t by = 1) = 0;
};

using sql_value = std::variant<std::monostate, std::int64_t, double, std::string>;  // NULL / int / real / text

struct sql_result {
  std::vector<std::string> columns;
  std::vector<std::vector<sql_value>> rows;
  std::int64_t affected = 0;  // rows changed by INSERT/UPDATE/DELETE
};

// SQL database: one statement per query, `?` placeholders bound from `params`.
class sql_database {
 public:
  virtual ~sql_database() = default;
  virtual task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) = 0;
  // Runs `body` in a transaction: committed if it returns, rolled back (and rethrown) if it throws.
  virtual task<void> transaction(std::move_only_function<task<void>(sql_database&)> body) = 0;
};

}  // namespace cbot::storage
