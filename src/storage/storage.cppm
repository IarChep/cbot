export module cbot.storage;
import std;
import cbot.error;
import cbot.core;

// Database-agnostic interfaces. An adapter implements one or both; which adapter is used is a
// runtime choice (config), hence virtual interfaces. Blocking drivers must run on run_blocking.
export namespace cbot::storage {

// Per-call options of kv_store.
struct kv_opts {
  // Shard whose partition owns the key (the chat id for chat and FSM data, the user id for user
  // data). Only the sharded memory store uses it; use the same hint for every access to a key.
  std::optional<std::int64_t> shard_hint;
};

// Optional abilities of a store, as bits of kv_store::capabilities().
enum class capability : std::uint32_t {
  ttl = 1,     // set(..., ttl) expires keys
  cas = 2,     // get_versioned / compare_and_set
  pubsub = 4,  // publish / subscribe (Redis)
};

// A value with its version (kv_store::get_versioned).
struct versioned {
  std::string json;
  std::uint64_t version = 0;
};

// Key -> JSON value store (fits Redis, SQL tables, files, ...).
class kv_store {
 public:
  virtual ~kv_store() = default;
  virtual std::uint32_t capabilities() const noexcept { return 0; }
  virtual task<std::optional<std::string>> get(std::string key, kv_opts o = {}) = 0;  // expired = absent
  // ttl 0 = forever
  virtual task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts o = {}) = 0;
  virtual task<bool> remove(std::string key, kv_opts o = {}) = 0;  // false if it did not exist
  // sorted by key, expired keys skipped
  virtual task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts o = {}) = 0;
  // Atomic add; an absent key counts as 0; the value is stored as decimal text. A value that is not
  // an integer throws storage_error.
  virtual task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) = 0;

  // --- batches (default: one call per key) ---
  virtual task<std::vector<std::optional<std::string>>> get_many(std::vector<std::string> keys, kv_opts o = {});
  virtual task<void> set_many(std::vector<std::pair<std::string, std::string>> items, std::chrono::seconds ttl = {},
                              kv_opts o = {});

  // --- versions (capability::cas; the default throws storage_error) ---
  // Every write (set, incr, compare_and_set) gives the key a new version: max(old + 1, now in µs),
  // so a key deleted and written again never gets back a version it had (no ABA).
  virtual task<std::optional<versioned>> get_versioned(std::string key, kv_opts o = {});
  // Writes only if the key's version is `expected` (0: the key is absent or expired); false otherwise.
  virtual task<bool> compare_and_set(std::string key, std::uint64_t expected, std::string json,
                                     std::chrono::seconds ttl = {}, kv_opts o = {});
};

// The version a write gives a key whose version was `old` (0: absent).
std::uint64_t next_version(std::uint64_t old) noexcept;

using sql_value = std::variant<std::monostate, std::int64_t, double, std::string>;  // NULL / int / real / text

struct sql_result {
  std::vector<std::string> columns;
  std::vector<std::vector<sql_value>> rows;
  std::int64_t affected = 0;  // rows changed by INSERT/UPDATE/DELETE
};

enum class sql_dialect { sqlite, postgres, mysql };

// One statement of a pipeline.
struct sql_statement {
  std::string sql;
  std::vector<sql_value> params;
};

// SQL database: one statement per query, `?` placeholders bound from `params`.
class sql_database {
 public:
  virtual ~sql_database() = default;
  virtual sql_dialect dialect() const noexcept = 0;
  virtual task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) = 0;
  // Statements sent together (Postgres: pipeline mode, no wait for each answer), results in order.
  // All or nothing: a failing statement throws storage_error naming it ("statement 2: ...") and none
  // of them stays applied. The default runs them one by one inside transaction().
  virtual task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements);
  // Runs `body` in a transaction: committed if it returns, rolled back (and rethrown) if it throws.
  virtual task<void> transaction(std::move_only_function<task<void>(sql_database&)> body) = 0;
};

// Runs statements one by one on `db` (already inside a transaction), naming a failing one.
task<std::vector<sql_result>> run_statements(sql_database& db, std::vector<sql_statement> statements);

}  // namespace cbot::storage
