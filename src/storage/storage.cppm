export module cbot.storage;
import std;
import cbot.error;
import cbot.json;
import cbot.net;

// Database-agnostic interfaces. An adapter implements one or both; which adapter is used is a
// runtime choice (config), hence virtual interfaces. Blocking drivers must run on net::run_blocking.
export namespace cbot::storage {

// Key -> JSON value store (fits Redis, SQL tables, files, ...).
class kv_store {
 public:
  virtual ~kv_store() = default;
  virtual net::task<std::optional<std::string>> get(std::string key) = 0;  // expired = absent
  // ttl 0 = forever
  virtual net::task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}) = 0;
  virtual net::task<bool> remove(std::string key) = 0;  // false if it did not exist
  // sorted by key, expired keys skipped
  virtual net::task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) = 0;
  // Atomic add; an absent key counts as 0; the value is stored as decimal text. A value that is not
  // an integer throws storage_error.
  virtual net::task<std::int64_t> incr(std::string key, std::int64_t by = 1) = 0;
};

// Typed access through cbot.json: any reflectable struct can be stored.
template <class T>
net::task<std::optional<T>> get(kv_store& kv, std::string key) {
  auto raw = co_await kv.get(key);
  if (!raw) co_return std::nullopt;
  auto v = json::parse<T>(*raw);
  if (!v) throw storage_error(std::format("kv '{}': {}", key, v.error()));
  co_return std::move(*v);
}

template <class T>
net::task<void> set(kv_store& kv, std::string key, const T& value) {
  return kv.set(std::move(key), json::serialize(value));  // serialized now: `value` may be a temporary
}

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
  virtual net::task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) = 0;
  // Runs `body` in a transaction: committed if it returns, rolled back (and rethrown) if it throws.
  virtual net::task<void> transaction(std::move_only_function<net::task<void>(sql_database&)> body) = 0;
};

}  // namespace cbot::storage
