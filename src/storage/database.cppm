export module cbot.storage.database;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {

// KV and SQL behind one object. KV works with every storage; SQL needs sqlite or postgres.
// Arguments are copied into the request before the first suspension, so temporaries are fine.
class database {
 public:
  explicit database(std::shared_ptr<kv_store> kv, std::shared_ptr<sql_database> sql = nullptr)
      : kv_(std::move(kv)), sql_(std::move(sql)) {}

  // --- KV: values are JSON (cbot.json) ---
  template <json::serializable T>
  task<std::optional<T>> get(std::string key, kv_opts o = {}) {
    auto raw = co_await kv().get(key, o);
    if (!raw) co_return std::nullopt;
    auto v = json::parse<T>(*raw);
    if (!v) throw storage_error(std::format("kv '{}': {}", key, v.error()));
    co_return std::move(*v);
  }
  template <json::serializable T>
  task<void> set(std::string key, const T& value, std::chrono::seconds ttl = {}, kv_opts o = {}) {
    return kv().set(std::move(key), json::serialize(value), ttl, o);
  }
  task<bool> remove(std::string key, kv_opts o = {}) { return kv().remove(std::move(key), o); }

  // Versions (stores with capability::cas): a value with the version to pass to compare_and_set.
  template <json::serializable T>
  struct versioned_value {
    T value;
    std::uint64_t version;
  };
  template <json::serializable T>
  task<std::optional<versioned_value<T>>> get_versioned(std::string key, kv_opts o = {}) {
    auto raw = co_await kv().get_versioned(key, o);
    if (!raw) co_return std::nullopt;
    auto v = json::parse<T>(raw->json);
    if (!v) throw storage_error(std::format("kv '{}': {}", key, v.error()));
    co_return versioned_value<T>{std::move(*v), raw->version};
  }
  // Writes only if the key's version is `expected` (0: absent); false otherwise.
  template <json::serializable T>
  task<bool> compare_and_set(std::string key, std::uint64_t expected, const T& value, std::chrono::seconds ttl = {},
                             kv_opts o = {}) {
    return kv().compare_and_set(std::move(key), expected, json::serialize(value), ttl, o);
  }
  template <json::serializable T>
  task<std::vector<std::optional<T>>> get_many(std::vector<std::string> keys, kv_opts o = {}) {
    auto raw = co_await kv().get_many(keys, o);
    std::vector<std::optional<T>> out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
      if (!raw[i]) {
        out.emplace_back();
        continue;
      }
      auto v = json::parse<T>(*raw[i]);
      if (!v) throw storage_error(std::format("kv '{}': {}", keys[i], v.error()));
      out.emplace_back(std::move(*v));
    }
    co_return out;
  }
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) {
    return kv().incr(std::move(key), by, o);
  }
  template <json::serializable T>
  task<std::vector<std::pair<std::string, T>>> scan(std::string prefix, kv_opts o = {}) {
    auto raw = co_await kv().scan(std::move(prefix), o);
    std::vector<std::pair<std::string, T>> out;
    out.reserve(raw.size());
    for (auto& [k, text] : raw) {
      auto v = json::parse<T>(text);
      if (!v) throw storage_error(std::format("kv '{}': {}", k, v.error()));
      out.emplace_back(std::move(k), std::move(*v));
    }
    co_return out;
  }

  // --- SQL: `?` placeholders ---
  template <sql_row R, sql_param... A>
  task<std::vector<R>> query(std::string sql, const A&... args) {
    return query_rows<R>(std::move(sql), std::vector<sql_value>{rows::to_sql(args)...});
  }
  // First row, or nullopt.
  template <sql_row R, sql_param... A>
  task<std::optional<R>> one(std::string sql, const A&... args) {
    return first_row<R>(std::move(sql), std::vector<sql_value>{rows::to_sql(args)...});
  }
  // Rows changed.
  template <sql_param... A>
  task<std::int64_t> exec(std::string sql, const A&... args) {
    return exec_params(std::move(sql), std::vector<sql_value>{rows::to_sql(args)...});
  }
  // INSERT INTO table(<field names>) VALUES(?, ...) from an aggregate's fields.
  template <class Row>
    requires std::is_aggregate_v<Row>
  task<std::int64_t> insert(std::string_view table, const Row& row) {
    static_assert(sql_row<Row> && !sql_scalar<Row>, "db.insert: Row must be a struct of scalars / optional scalars");
    if (!rows::valid_table_name(table)) throw std::invalid_argument(std::format("db.insert: bad table name '{}'", table));
    std::string cols, marks;
    std::vector<sql_value> params;
    template for (constexpr auto m : rows::fields_of<Row>()) {
      if (!cols.empty()) cols += ", ", marks += ", ";
      cols += rows::column_of(m);
      marks += '?';
      params.push_back(rows::to_sql(row.[:m:]));
    }
    return exec_params(std::format("INSERT INTO {}({}) VALUES({})", table, cols, marks), std::move(params));
  }

  // Runs `body` in a transaction; KV and SQL calls on its `database&` argument are part of it.
  // Committed if `body` returns, rolled back (and rethrown) if it throws. Calls on the outer
  // database (c.db()) inside `body` wait for the transaction and fail after busy_timeout.
  task<void> tx(std::move_only_function<task<void>(database&)> body);

  // Applies steps[version..] in order, each in its own transaction with the new version number
  // (table cbot_schema). Only ever append steps: fewer steps than the stored version throws.
  task<void> migrate(std::vector<std::string> steps);

  bool has_sql() const noexcept { return sql_ != nullptr; }
  kv_store& kv() { return *kv_; }
  // The stores themselves (shard_view builds another shard's database from them).
  std::shared_ptr<kv_store> kv_shared() const noexcept { return kv_; }
  std::shared_ptr<sql_database> sql_shared() const noexcept { return sql_; }
  sql_database& sql() {
    if (!sql_) throw storage_error("SQL needs sqlite or postgres storage");
    return *sql_;
  }

 private:
  template <class R>
  task<std::vector<R>> query_rows(std::string sql, std::vector<sql_value> params) {
    auto r = co_await this->sql().query(std::move(sql), std::move(params));
    std::vector<R> out;
    out.reserve(r.rows.size());
    for (std::size_t i = 0; i < r.rows.size(); ++i) out.push_back(rows::row_to<R>(r, i));
    co_return out;
  }
  template <class R>
  task<std::optional<R>> first_row(std::string sql, std::vector<sql_value> params) {
    auto r = co_await this->sql().query(std::move(sql), std::move(params));
    if (r.rows.empty()) co_return std::nullopt;
    co_return rows::row_to<R>(r, 0);
  }
  task<std::int64_t> exec_params(std::string sql, std::vector<sql_value> params) {
    auto r = co_await this->sql().query(std::move(sql), std::move(params));
    co_return r.affected;
  }

  std::shared_ptr<kv_store> kv_;
  std::shared_ptr<sql_database> sql_;
};

}  // namespace cbot::storage
