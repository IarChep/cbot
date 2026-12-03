export module cbot.storage;
import std;
import cbot.error;
import cbot.core;

// The storage core (spec docs/superpowers/specs/2026-11-25-cbot-storage-plugins-design.md): op<R>,
// the facet concepts a provider satisfies, the dialect as data, URLs. The old virtual interfaces
// (kv_store, sql_database) below are removed once the library runs on collections (plan task 17).
export namespace cbot::storage {

// ---- op<R>: the result of a storage operation ----

// Either a value that is already there (no coroutine frame: a hit in memory or in a cache) or a
// task to await. Errors and stops behave as with task. Await it where it is made.
template <class R>
class [[nodiscard]] op {
 public:
  op(R v) noexcept(std::is_nothrow_move_constructible_v<R>) : ready_(true) { std::construct_at(&v_, std::move(v)); }
  op(task<R> t) noexcept : t_(std::move(t)) {}
  op(op&& o) noexcept(std::is_nothrow_move_constructible_v<R>) : ready_(o.ready_), t_(std::move(o.t_)) {
    if (ready_) std::construct_at(&v_, std::move(o.v_));
  }
  op& operator=(op&&) = delete;
  ~op() {
    if (ready_) std::destroy_at(&v_);
  }

  bool await_ready() const noexcept { return ready_; }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    return t_.await_suspend(h);
  }
  R await_resume() { return ready_ ? R(std::move(v_)) : t_.await_resume(); }

 private:
  bool ready_ = false;
  union {
    R v_;
  };
  task<R> t_;
};

template <>
class [[nodiscard]] op<void> {
 public:
  op() noexcept = default;  // done
  op(task<void> t) noexcept : ready_(false), t_(std::move(t)) {}
  op(op&&) noexcept = default;
  op& operator=(op&&) = delete;

  bool await_ready() const noexcept { return ready_; }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    return t_.await_suspend(h);
  }
  void await_resume() {
    if (!ready_) t_.await_resume();
  }

 private:
  bool ready_ = true;
  task<void> t_;
};

// How long a statement waits for a free connection of the pool, and SQLite for its file lock
// between the connections of several shards.
inline constexpr std::chrono::milliseconds default_busy_timeout{30'000};

// ---- URLs ----

// A storage URL: scheme://[user[:password]@]host[:port][/path][?k=v&...], or the short forms
// `memory`, `sqlite:<path>`, `tiered:<role>+<role>`. user, password, path and query values are
// percent-decoded. `text` is the URL as given (it may hold a password: never log it).
struct url {
  std::string scheme, user, password, host;
  std::uint16_t port = 0;
  std::string path;
  std::map<std::string, std::string> query;
  std::string text;
};
// Throws config_error naming the part that is wrong, never the URL itself.
url parse_url(std::string_view text);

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

enum class legacy_sql_kind { sqlite, postgres, mysql };

// ---- facets (spec 4) ----

// Optional abilities of a provider; checked at compile time with a static binding, at start otherwise.
struct capabilities {
  bool ttl = false;           // writes may expire
  bool cas = false;           // versions: create / replace / remove with an expected version
  bool atomic_batch = false;  // a batch of record writes applies all or nothing
  bool pubsub = false;
  bool pipeline = false;      // SQL statements sent without waiting for each answer
};

// How a batch of writes applies: all or nothing, or each on its own (one result per write).
enum class batch_mode { atomic, independent };

// A SQL database's differences, as data: the library builds every statement it runs from these
// (no `if postgres` in common code).
struct sql_dialect {
  enum class placeholder_style { question, dollar };  // `?` or `$1, $2, ...`
  enum class upsert_style { on_conflict, on_duplicate_key };
  std::string_view name;
  placeholder_style placeholders = placeholder_style::question;
  upsert_style upsert = upsert_style::on_conflict;
  bool returning = true;  // INSERT/UPDATE ... RETURNING
  char quote = '"';       // identifier quote
  std::string_view int_type = "INTEGER", real_type = "REAL", text_type = "TEXT";
  std::string_view key_text_type = "TEXT";  // a text primary key (MySQL: VARCHAR(255))
  // A text column starts with a parameter: {col} and {arg} are replaced.
  std::string_view prefix_match = "substr({col}, 1, length({arg})) = {arg}";
  std::string_view begin = "BEGIN", commit = "COMMIT", rollback = "ROLLBACK";
  bool supports_pipeline = false;
  std::string_view order_bytes = "";  // ORDER BY a text column in byte order (Postgres: COLLATE "C")
  std::string_view lock_suffix = "";  // SELECT ... that locks the row until the transaction ends
  // The columns of the table named by the one parameter: (name, type, nullable 0/1, primary key 0/1).
  std::string_view columns_query = "";
  // Changes a column's type and nullability: {t}, {c}, {type}, {null} (set_not_null or drop_not_null).
  // Empty: the database cannot (SQLite) — the table is rebuilt.
  std::string_view alter_column = "";
  std::string_view set_not_null = "NOT NULL", drop_not_null = "NULL";
};

// How a table is checked against its type when it is opened (storage spec 6).
enum class schema_mode {
  create,    // create a missing table, add missing columns; anything else fails the start with SQL
  validate,  // compare only: every difference fails the start, nothing is written
  off,       // the user owns the schema
};

// A statement and a stable id (0: run once) under which a connection may keep it prepared.
struct statement_ref {
  std::string_view text;
  std::uint32_t id = 0;
};

// A value of a record space with its version (0: absent).
struct record {
  std::string value;
  std::uint64_t version = 0;
};
struct record_opts {
  std::optional<std::int64_t> shard_hint;  // the partition that owns the key (memory)
};
// Which record space to open: a table (SQL) or a key prefix (key-value stores).
struct space_spec {
  std::string name;
  bool ttl = false;  // writes may expire
  schema_mode schema = schema_mode::create;  // a table (SQL)
};

// One connection of a SQL provider. The library's pool calls it one statement at a time.
template <class C>
concept sql_connection = requires(C& c, statement_ref s, std::span<const sql_value> params) {
  { c.exec(s, params) } -> std::same_as<op<sql_result>>;
  { c.reset() } -> std::same_as<op<void>>;  // back to a clean idle state, no open transaction
};

template <class P>
concept sql_provider = requires(P& p) {
  typename P::connection;
  requires sql_connection<typename P::connection>;
  { P::dialect } -> std::convertible_to<const sql_dialect&>;
  { p.connect() } -> std::same_as<op<typename P::connection>>;
};

template <class S>
concept records_space = requires(S& s, std::string k, std::string v, std::uint64_t ver, std::chrono::milliseconds ttl,
                                 std::int64_t d, std::optional<std::uint64_t> expected, record_opts o) {
  { s.get(k, o) } -> std::same_as<op<std::optional<record>>>;
  { s.put(k, v, ttl, o) } -> std::same_as<op<std::uint64_t>>;  // the new version
  { s.create(k, v, ttl, o) } -> std::same_as<op<bool>>;        // false: the key exists
  { s.replace(k, v, ver, ttl, o) } -> std::same_as<op<bool>>;  // false: another version
  { s.remove(k, expected, o) } -> std::same_as<op<bool>>;      // false: absent or another version
  { s.add(k, d, o) } -> std::same_as<op<std::int64_t>>;        // atomic integer add; absent counts as 0
  { s.scan(k, o) } -> std::same_as<op<std::vector<std::pair<std::string, record>>>>;  // by key, live only
};

template <class P>
concept records_provider = requires(P& p, space_spec sp) {
  typename P::space;
  requires records_space<typename P::space>;
  { P::caps } -> std::convertible_to<const capabilities&>;
  { p.open_space(sp) } -> std::same_as<op<typename P::space>>;
};

}  // namespace cbot::storage

export namespace cbot {

// [[=cbot::storage_provider("mongo")]] on a provider type: cbot::app<^^ns> finds it by scanning and
// registers it for that URL scheme (spec 2).
struct storage_provider_t {
  const char* scheme;  // from std::define_static_string
};
consteval storage_provider_t storage_provider(std::string_view scheme) { return {std::define_static_string(scheme)}; }

// Collections (storage spec 5.2): [[=cbot::table("bot_users")]] on a row type, on its fields
// [[=cbot::column("tg_id")]], [[=cbot::key]] (the primary key column; the collection's key fills
// it) and [[=cbot::version]] (gets the record's version on reads; not a column of its own).
struct table_t {
  const char* name;
};
consteval table_t table(std::string_view name) { return {std::define_static_string(name)}; }
struct column_t {
  const char* name;
};
consteval column_t column(std::string_view name) { return {std::define_static_string(name)}; }
struct key_t {};
inline constexpr key_t key{};
struct version_t {};
inline constexpr version_t version{};
// [[=cbot::collection_impl("fsm")]] on a type of the user's: it implements that collection instead
// of the library (found by cbot::app<^^ns>; constructed from the role, storage::role_handle&).
struct collection_impl_t {
  const char* name;
};
consteval collection_impl_t collection_impl(std::string_view name) { return {std::define_static_string(name)}; }

}  // namespace cbot

export namespace cbot::storage {

// What register_provider accepts: opened on every shard from the role's URL.
template <class P>
concept storage_provider_type = (sql_provider<P> || records_provider<P>) && requires(const url& u) {
  { P::open(u) } -> std::same_as<task<P>>;
};

// One statement of a pipeline.
struct sql_statement {
  std::string sql;
  std::vector<sql_value> params;
};

// SQL database: one statement per query, `?` placeholders bound from `params`.
class sql_database {
 public:
  virtual ~sql_database() = default;
  virtual legacy_sql_kind dialect() const noexcept = 0;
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

// ---- rows: how an aggregate maps to SQL values and back (the database facade and collections) ----

export namespace cbot::storage::rows {

template <class T> inline constexpr bool is_opt = false;
template <class T> inline constexpr bool is_opt<std::optional<T>> = true;

template <class T>
concept scalar = std::same_as<T, bool> || std::integral<T> || std::floating_point<T> || std::same_as<T, std::string>;

template <class T>
concept text_or_scalar =
    scalar<T> || std::same_as<T, std::string_view> || std::same_as<T, const char*> || std::same_as<T, char*>;

// A field's column: [[=cbot::column("name")]], else its name (`from_` -> "from", as cbot.json).
consteval std::string_view column_of(std::meta::info member) {
  auto a = std::meta::annotations_of_with_type(member, ^^cbot::column_t);
  if (!a.empty()) return std::meta::extract<cbot::column_t>(a[0]).name;
  auto n = std::meta::identifier_of(member);
  if (n.ends_with('_')) n.remove_suffix(1);
  return n;
}
consteval bool is_key_field(std::meta::info member) {
  return !std::meta::annotations_of_with_type(member, ^^cbot::key_t).empty();
}
consteval bool is_version_field(std::meta::info member) {
  return !std::meta::annotations_of_with_type(member, ^^cbot::version_t).empty();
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

}  // namespace cbot::storage::rows

export namespace cbot::storage {

// A value bound to a `?` placeholder.
template <class T>
concept sql_param = rows::text_or_scalar<std::decay_t<T>> ||
                    (rows::is_opt<T> && rows::text_or_scalar<typename T::value_type>);

// What a result row maps to: one scalar (first column), or an aggregate whose fields are scalars or
// optional scalars, matched to columns by name.
template <class T>
concept sql_scalar = rows::scalar<T>;
template <class T>
concept sql_row = sql_scalar<T> || (std::is_class_v<T> && std::is_aggregate_v<T> && rows::row_fields_ok<T>());

}  // namespace cbot::storage

export namespace cbot::storage::rows {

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

}  // namespace cbot::storage::rows

