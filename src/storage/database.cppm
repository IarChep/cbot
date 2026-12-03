// The storage facade of one role (storage spec 4.5, 5.1): c.db() and c.db("role"). Typed KV in the
// role's `kv` collection (JSON values, a TTL per call), SQL through the role's binding, short
// transactions (the KV of a role whose records are SQL tables takes part in them), batches in an
// explicit mode, migrations. shard_storage: one shard's roles (each distinct URL opened once), its
// collections and a facade per role.
export module cbot.storage.database;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.roles;
import cbot.storage.collection;

export namespace cbot::storage {

// Per-call options of the KV methods.
struct kv_opts {
  // The shard whose partition owns the key (the memory store): the chat id for chat data, the user
  // id for user data. Use the same hint for every access to a key.
  std::optional<std::int64_t> shard_hint;
};

// Arguments are copied into the request before the first suspension, so temporaries are fine.
class database {
 public:
  // The facade of `role`, whose KV is the record space `kv`; `kv_table` holds that space's statements
  // when it is a table of the role's SQL (a transaction then holds KV too), else it is null.
  database(role_handle& role, any_records& kv, std::shared_ptr<const table_statements> kv_table) noexcept
      : role_(&role), sql_(role.sql()), kv_(&kv), kv_table_(std::move(kv_table)) {}
  database(const database&) = delete;
  database& operator=(const database&) = delete;

  // --- KV: values are JSON (cbot.json); a hit in memory is answered without a coroutine frame ---
  template <json::serializable T>
  op<std::optional<T>> get(std::string key, kv_opts o = {}) {
    auto r = kv().get(key, {o.shard_hint});
    if (r.await_ready()) return parse<T>(r.await_resume(), key);
    return get_slow<T>(std::move(r), std::move(key));
  }
  // ttl 0: forever
  template <json::serializable T>
  op<void> set(std::string key, const T& value, std::chrono::seconds ttl = {}, kv_opts o = {}) {
    auto r = kv().put(std::move(key), json::serialize(value), ttl, {o.shard_hint});
    if (r.await_ready()) {
      (void)r.await_resume();
      return {};
    }
    return drop(std::move(r));
  }
  // false if it did not exist
  op<bool> remove(std::string key, kv_opts o = {}) { return kv().remove(std::move(key), {}, {o.shard_hint}); }
  // Atomic add; an absent key counts as 0; the value is kept as decimal text. A value that is not an
  // integer throws storage_error (invalid).
  op<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) {
    return kv().add(std::move(key), by, {o.shard_hint});
  }
  // A value with the version to pass to compare_and_set.
  template <json::serializable T>
  task<std::optional<versioned_value<T>>> get_versioned(std::string key, kv_opts o = {}) {
    auto r = co_await kv().get(key, {o.shard_hint});
    if (!r) co_return std::nullopt;
    co_return versioned_value<T>{value_of<T>(r->value, key), r->version};
  }
  // Writes only if the key's version is `expected` (0: absent); false otherwise.
  template <json::serializable T>
  op<bool> compare_and_set(std::string key, std::uint64_t expected, const T& value, std::chrono::seconds ttl = {},
                           kv_opts o = {}) {
    if (expected == 0) return kv().create(std::move(key), json::serialize(value), ttl, {o.shard_hint});
    return kv().replace(std::move(key), json::serialize(value), expected, ttl, {o.shard_hint});
  }
  template <json::serializable T>
  task<std::vector<std::optional<T>>> get_many(std::vector<std::string> keys, kv_opts o = {}) {
    std::vector<std::optional<T>> out;
    out.reserve(keys.size());
    record_opts ro{o.shard_hint};  // named: a braced temporary in a looping coroutine is an ICE in GCC 16
    for (auto& k : keys) {
      auto r = co_await kv().get(k, ro);
      out.push_back(r ? std::optional<T>(value_of<T>(r->value, k)) : std::nullopt);
    }
    co_return out;
  }
  // Keys starting with `prefix`, sorted, expired ones skipped.
  template <json::serializable T>
  task<std::vector<std::pair<std::string, T>>> scan(std::string prefix, kv_opts o = {}) {
    auto raw = co_await kv().scan(std::move(prefix), {o.shard_hint});
    std::vector<std::pair<std::string, T>> out;
    out.reserve(raw.size());
    for (auto& [k, r] : raw) {
      auto v = value_of<T>(r.value, k);
      out.emplace_back(std::move(k), std::move(v));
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
  // One statement, as the database returns it.
  task<sql_result> run(std::string sql, std::vector<sql_value> params = {});

  // Runs `body` in a transaction of the role's SQL: its argument's SQL calls, and KV calls when the
  // role's records are SQL tables, are part of it (a role with records of its provider's own refuses
  // KV inside: storage_error, unsupported). Committed if `body` returns, rolled back (and rethrown) if
  // it throws. Calls on the outer database inside `body` wait for a free connection and fail after
  // the busy timeout.
  task<void> tx(std::move_only_function<task<void>(database&)> body);

  // A batch in the mode written in the call: atomic (all or nothing: a failing statement throws
  // "statement N: ..." and none stays applied) or independent (one result or error per statement).
  task<independent_results> pipeline(batch_mode mode, std::vector<sql_statement> statements);

  // Applies steps[version..] in order, each in its own transaction with the new version number
  // (table cbot_schema). Only ever append steps: fewer steps than the stored version throws.
  task<void> migrate(std::vector<std::string> steps);

  bool has_sql() const noexcept { return sql_ != nullptr; }
  // The role's SQL binding, outside transactions; storage_error (unsupported) for a role without SQL.
  any_sql& sql();
  role_handle& role() noexcept { return *role_; }

 private:
  database(database& outer, sql_tx& tx);  // the facade of a transaction (tx)

  inline any_records& kv() {
    if (!kv_) [[unlikely]]
      no_kv();
    return *kv_;
  }
  [[noreturn]] static void no_kv();
  template <class T>
  static T value_of(const std::string& text, std::string_view key) {
    auto v = json::parse<T>(text);
    if (!v) throw storage_error(storage_errc::invalid, std::format("kv '{}': {}", key, v.error()));
    return std::move(*v);
  }
  template <class T>
  static std::optional<T> parse(std::optional<record> r, std::string_view key) {
    if (!r) return std::nullopt;
    return value_of<T>(r->value, key);
  }
  template <class T>
  static task<std::optional<T>> get_slow(op<std::optional<record>> o, std::string key) {
    co_return parse<T>(co_await std::move(o), key);
  }
  static task<void> drop(op<std::uint64_t> o);
  template <class R>
  task<std::vector<R>> query_rows(std::string sql, std::vector<sql_value> params) {
    auto r = co_await run(std::move(sql), std::move(params));
    std::vector<R> out;
    out.reserve(r.rows.size());
    for (std::size_t i = 0; i < r.rows.size(); ++i) out.push_back(rows::row_to<R>(r, i));
    co_return out;
  }
  template <class R>
  task<std::optional<R>> first_row(std::string sql, std::vector<sql_value> params) {
    auto r = co_await run(std::move(sql), std::move(params));
    if (r.rows.empty()) co_return std::nullopt;
    co_return rows::row_to<R>(r, 0);
  }
  task<std::int64_t> exec_params(std::string sql, std::vector<sql_value> params);

  role_handle* role_;
  any_sql* sql_;
  sql_tx* tx_ = nullptr;  // inside tx: every statement goes here
  any_records* kv_;       // null inside a transaction of a role whose KV is not SQL
  std::shared_ptr<const table_statements> kv_table_;
  // a transaction's own: the engine over its statements and the KV over that
  std::unique_ptr<tx_engine> tx_engine_;
  std::unique_ptr<any_records> tx_kv_;
};

// One shard's storage: its roles (each distinct URL opened once), the collections over them and a
// facade per role, each with its `kv` (collections."kv@<role>", or "kv" for the default role).
class shard_storage {
 public:
  // `roles`: role -> URL, resolved (cbot::storage_roles); `settings`: the config's collections.
  static task<std::unique_ptr<shard_storage>> open(std::map<std::string, std::string> roles,
                                                   std::map<std::string, collection_settings> settings);
  shard_storage(const shard_storage&) = delete;
  shard_storage& operator=(const shard_storage&) = delete;

  // An unknown role throws storage_error (invalid) naming the configured ones.
  database& db(std::string_view role = "default");
  role_handle& role(std::string_view role);
  collections& cols() noexcept { return *cols_; }

 private:
  shard_storage() = default;
  [[noreturn]] void unknown(std::string_view role) const;

  std::map<std::string, std::unique_ptr<role_handle>> by_url_;  // the owners; destroyed last
  std::map<std::string, role_handle*, std::less<>> roles_;
  std::unique_ptr<collections> cols_;
  std::map<std::string, std::unique_ptr<database>, std::less<>> dbs_;
};

}  // namespace cbot::storage
