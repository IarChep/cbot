export module cbot.storage.database;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage;

namespace cbot::storage::detail {

template <class T> inline constexpr bool is_opt = false;
template <class T> inline constexpr bool is_opt<std::optional<T>> = true;

template <class T>
concept scalar = std::same_as<T, bool> || std::integral<T> || std::floating_point<T> || std::same_as<T, std::string>;

template <class T>
concept text_or_scalar =
    scalar<T> || std::same_as<T, std::string_view> || std::same_as<T, const char*> || std::same_as<T, char*>;

consteval std::string_view column_of(std::meta::info member) {
  auto n = std::meta::identifier_of(member);
  if (n.ends_with('_')) n.remove_suffix(1);  // same rule as cbot.json: `from_` <-> "from"
  return n;
}

template <class T>
consteval auto fields_of() {
  return std::define_static_array(
      std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged()));
}

template <class T>
consteval bool row_fields_ok() {
  bool ok = true;
  template for (constexpr auto m : fields_of<T>()) {
    using F = [:std::meta::type_of(m):];
    if constexpr (is_opt<F>)
      ok = ok && scalar<typename F::value_type>;
    else
      ok = ok && scalar<F>;
  }
  return ok;
}

}  // namespace cbot::storage::detail

export namespace cbot::storage {

// A value bound to a `?` placeholder.
template <class T>
concept sql_param = detail::text_or_scalar<std::decay_t<T>> ||
                    (detail::is_opt<T> && detail::text_or_scalar<typename T::value_type>);

// What a result row maps to: one scalar (first column), or an aggregate whose fields are scalars or
// optional scalars, matched to columns by name.
template <class T>
concept sql_scalar = detail::scalar<T>;
template <class T>
concept sql_row = sql_scalar<T> || (std::is_class_v<T> && std::is_aggregate_v<T> && detail::row_fields_ok<T>());

}  // namespace cbot::storage

namespace cbot::storage::detail {

template <class A>
sql_value to_sql(const A& a) {
  if constexpr (is_opt<A>)
    return a ? to_sql(*a) : sql_value();
  else if constexpr (std::same_as<A, bool>)
    return sql_value(std::int64_t{a ? 1 : 0});
  else if constexpr (std::integral<A>)
    return sql_value(std::int64_t(a));
  else if constexpr (std::floating_point<A>)
    return sql_value(double(a));
  else
    return sql_value(std::string(a));
}

template <class F>
F from_sql(const sql_value& v, std::string_view column) {
  if constexpr (is_opt<F>) {
    if (std::holds_alternative<std::monostate>(v)) return std::nullopt;
    return from_sql<typename F::value_type>(v, column);
  } else {
    auto bad = [&](std::string_view want) -> storage_error {
      static constexpr std::string_view kinds[] = {"NULL", "integer", "real", "text"};
      return storage_error(std::format("column '{}': expected {}, got {}", column, want, kinds[v.index()]));
    };
    if constexpr (std::same_as<F, std::string>) {
      if (auto* s = std::get_if<std::string>(&v)) return *s;
      throw bad("text");
    } else if constexpr (std::floating_point<F>) {
      if (auto* d = std::get_if<double>(&v)) return F(*d);
      if (auto* i = std::get_if<std::int64_t>(&v)) return F(*i);
      throw bad("a number");
    } else {
      auto* i = std::get_if<std::int64_t>(&v);
      if (!i) throw bad(std::same_as<F, bool> ? "0/1" : "integer");
      if constexpr (std::same_as<F, bool>) {
        return *i != 0;
      } else {
        if (!std::in_range<F>(*i)) throw storage_error(std::format("column '{}': {} is out of range", column, *i));
        return F(*i);
      }
    }
  }
}

template <class R>
R row_to(const sql_result& r, std::size_t i) {
  const auto& row = r.rows[i];
  if constexpr (scalar<R>) {
    if (row.empty()) throw storage_error("query returned no columns");
    return from_sql<R>(row[0], r.columns.empty() ? "1" : r.columns[0]);
  } else {
    R out{};
    template for (constexpr auto m : fields_of<R>()) {
      constexpr std::string_view name = column_of(m);
      auto it = std::ranges::find(r.columns, name);
      if (it != r.columns.end()) {
        out.[:m:] = from_sql<std::remove_cvref_t<decltype(out.[:m:])>>(row[std::size_t(it - r.columns.begin())], name);
      } else if constexpr (!std::meta::has_default_member_initializer(m)) {
        throw storage_error(std::format("column '{}': missing from the result", name));
      }
    }
    return out;
  }
}

bool valid_table_name(std::string_view t) {
  return !t.empty() && std::ranges::all_of(t, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.'; });
}

}  // namespace cbot::storage::detail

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
    return query_rows<R>(std::move(sql), std::vector<sql_value>{detail::to_sql(args)...});
  }
  // First row, or nullopt.
  template <sql_row R, sql_param... A>
  task<std::optional<R>> one(std::string sql, const A&... args) {
    return first_row<R>(std::move(sql), std::vector<sql_value>{detail::to_sql(args)...});
  }
  // Rows changed.
  template <sql_param... A>
  task<std::int64_t> exec(std::string sql, const A&... args) {
    return exec_params(std::move(sql), std::vector<sql_value>{detail::to_sql(args)...});
  }
  // INSERT INTO table(<field names>) VALUES(?, ...) from an aggregate's fields.
  template <class Row>
    requires std::is_aggregate_v<Row>
  task<std::int64_t> insert(std::string_view table, const Row& row) {
    static_assert(sql_row<Row> && !sql_scalar<Row>, "db.insert: Row must be a struct of scalars / optional scalars");
    if (!detail::valid_table_name(table)) throw std::invalid_argument(std::format("db.insert: bad table name '{}'", table));
    std::string cols, marks;
    std::vector<sql_value> params;
    template for (constexpr auto m : detail::fields_of<Row>()) {
      if (!cols.empty()) cols += ", ", marks += ", ";
      cols += detail::column_of(m);
      marks += '?';
      params.push_back(detail::to_sql(row.[:m:]));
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
    for (std::size_t i = 0; i < r.rows.size(); ++i) out.push_back(detail::row_to<R>(r, i));
    co_return out;
  }
  template <class R>
  task<std::optional<R>> first_row(std::string sql, std::vector<sql_value> params) {
    auto r = co_await this->sql().query(std::move(sql), std::move(params));
    if (r.rows.empty()) co_return std::nullopt;
    co_return detail::row_to<R>(r, 0);
  }
  task<std::int64_t> exec_params(std::string sql, std::vector<sql_value> params) {
    auto r = co_await this->sql().query(std::move(sql), std::move(params));
    co_return r.affected;
  }

  std::shared_ptr<kv_store> kv_;
  std::shared_ptr<sql_database> sql_;
};

}  // namespace cbot::storage
