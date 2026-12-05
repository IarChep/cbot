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

// The `?` placeholders of `sql`: those outside '...' strings ('' inside one is a quote), "..."
// identifiers, -- comments (to the end of the line) and /* */ comments.
constexpr std::size_t count_placeholders(std::string_view sql) noexcept {
  std::size_t n = 0;
  for (std::size_t i = 0; i < sql.size(); ++i) {
    char c = sql[i];
    if (c == '\'' || c == '"') {
      auto end = sql.find(c, i + 1);  // '' inside a string: two strings in a row, the count is the same
      if (end == sql.npos) break;
      i = end;
    } else if (c == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
      auto end = sql.find('\n', i + 2);
      if (end == sql.npos) break;
      i = end;
    } else if (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
      auto end = sql.find("*/", i + 2);
      if (end == sql.npos) break;
      i = end + 1;
    } else if (c == '?') {
      ++n;
    }
  }
  return n;
}

namespace detail {
consteval std::string decimal(std::size_t v) {
  std::string s;
  do {
    s.insert(s.begin(), char('0' + v % 10));
    v /= 10;
  } while (v != 0);
  return s;
}
}  // namespace detail

// The text of db.query/one/exec: a string literal whose `?` count must equal the number of
// arguments A, checked at compile time (spec I.3), as std::format_string checks a format. A
// mismatch is a compile error saying "SQL has 2 placeholder(s), 1 argument(s) given".
template <class... A>
struct sql_text {
  std::string_view text;
  template <std::size_t N>
  consteval sql_text(const char (&s)[N]) : text(s, N - 1) {
    auto n = count_placeholders(text);
    if (n != sizeof...(A))
      throw std::define_static_string("SQL has " + detail::decimal(n) + " placeholder(s), " + detail::decimal(sizeof...(A)) +
                                      " argument(s) given");
  }
};

// SQL made at run time: db.query<R>(dynamic_sql{text}, args...). Its `?` are counted when it runs:
// storage_error (invalid) on a mismatch.
struct dynamic_sql {
  std::string text;
};

// The run-time check of dynamic_sql.
void check_placeholders(std::string_view sql, std::size_t args);

// The KV and SQL calls of a facade, over what the facade D gives: kv() (a record space: any_records,
// or a provider's space for the static binding) and run(sql, params) (one statement). Arguments are
// copied into the request before the first suspension, so temporaries are fine.
template <class D>
class db_api {
 public:
  // --- KV: values are JSON (cbot.json); a hit in memory is answered without a coroutine frame ---
  template <json::serializable T>
  op<std::optional<T>> get(std::string key, kv_opts o = {}) {
    auto r = self().kv().get(key, record_opts{o.shard_hint});
    if (r.await_ready()) return ready_value<T>(r.await_resume(), key);
    return get_slow<T>(std::move(r), std::move(key));
  }
  // ttl 0: forever
  template <json::serializable T>
  op<void> set(std::string key, const T& value, std::chrono::seconds ttl = {}, kv_opts o = {}) {
    auto r = self().kv().put(std::move(key), json::serialize(value), ttl, record_opts{o.shard_hint});
    if (r.await_ready()) {
      (void)r.await_resume();
      return {};
    }
    return drop(std::move(r));
  }
  // false if it did not exist
  op<bool> remove(std::string key, kv_opts o = {}) {
    return self().kv().remove(std::move(key), std::nullopt, record_opts{o.shard_hint});
  }
  // Atomic add; an absent key counts as 0; the value is kept as decimal text. A value that is not an
  // integer throws storage_error (invalid).
  op<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) {
    return self().kv().add(std::move(key), by, record_opts{o.shard_hint});
  }
  // A value with the version to pass to compare_and_set.
  template <json::serializable T>
  task<std::optional<versioned_value<T>>> get_versioned(std::string key, kv_opts o = {}) {
    auto r = co_await self().kv().get(key, record_opts{o.shard_hint});
    if (!r) co_return std::nullopt;
    co_return versioned_value<T>{value_of<T>(r->value, key), r->version};
  }
  // Writes only if the key's version is `expected` (0: absent); false otherwise.
  template <json::serializable T>
  op<bool> compare_and_set(std::string key, std::uint64_t expected, const T& value, std::chrono::seconds ttl = {},
                           kv_opts o = {}) {
    if (expected == 0) return self().kv().create(std::move(key), json::serialize(value), ttl, record_opts{o.shard_hint});
    return self().kv().replace(std::move(key), json::serialize(value), expected, ttl, record_opts{o.shard_hint});
  }
  template <json::serializable T>
  task<std::vector<std::optional<T>>> get_many(std::vector<std::string> keys, kv_opts o = {}) {
    std::vector<std::optional<T>> out;
    out.reserve(keys.size());
    record_opts ro{o.shard_hint};  // named: a braced temporary in a looping coroutine is an ICE in GCC 16
    for (auto& k : keys) {
      auto r = co_await self().kv().get(k, ro);
      out.push_back(r ? std::optional<T>(value_of<T>(r->value, k)) : std::nullopt);
    }
    co_return out;
  }
  // Keys starting with `prefix`, sorted, expired ones skipped.
  template <json::serializable T>
  task<std::vector<std::pair<std::string, T>>> scan(std::string prefix, kv_opts o = {}) {
    auto raw = co_await self().kv().scan(std::move(prefix), record_opts{o.shard_hint});
    std::vector<std::pair<std::string, T>> out;
    out.reserve(raw.size());
    for (auto& [k, r] : raw) {
      auto v = value_of<T>(r.value, k);
      out.emplace_back(std::move(k), std::move(v));
    }
    co_return out;
  }

  // --- SQL: `?` placeholders, as many as arguments: checked at compile time for a literal
  // (sql_text), when it runs for SQL made at run time (dynamic_sql{text}: storage_error, invalid) ---
  template <sql_row R, sql_param... A>
  task<std::vector<R>> query(sql_text<std::type_identity_t<A>...> sql, const A&... args) {
    return query_rows<R>(std::string(sql.text), std::vector<sql_value>{rows::to_sql(args)...});
  }
  template <sql_row R, sql_param... A>
  task<std::vector<R>> query(dynamic_sql sql, const A&... args) {
    return query_rows<R>(std::move(sql.text), std::vector<sql_value>{rows::to_sql(args)...}, true);
  }
  // First row, or nullopt.
  template <sql_row R, sql_param... A>
  task<std::optional<R>> one(sql_text<std::type_identity_t<A>...> sql, const A&... args) {
    return first_row<R>(std::string(sql.text), std::vector<sql_value>{rows::to_sql(args)...});
  }
  template <sql_row R, sql_param... A>
  task<std::optional<R>> one(dynamic_sql sql, const A&... args) {
    return first_row<R>(std::move(sql.text), std::vector<sql_value>{rows::to_sql(args)...}, true);
  }
  // Rows changed.
  template <sql_param... A>
  task<std::int64_t> exec(sql_text<std::type_identity_t<A>...> sql, const A&... args) {
    return affected(std::string(sql.text), std::vector<sql_value>{rows::to_sql(args)...});
  }
  template <sql_param... A>
  task<std::int64_t> exec(dynamic_sql sql, const A&... args) {
    return affected(std::move(sql.text), std::vector<sql_value>{rows::to_sql(args)...}, true);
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
    return affected(std::format("INSERT INTO {}({}) VALUES({})", table, cols, marks), std::move(params));
  }

 private:
  D& self() noexcept { return static_cast<D&>(*this); }
  template <class T>
  static T value_of(const std::string& text, std::string_view key) {
    T out{};
    read_into(text, out, key);
    return out;
  }
  template <class T>
  static void read_into(const std::string& text, T& out, std::string_view key) {
    if (auto r = json::parse_into(text, out); !r)
      throw storage_error(storage_errc::invalid, std::format("kv '{}': {}", key, r.error()));
  }
  // The value read straight into the optional the op holds: one move of it, into the op.
  template <class T>
  static op<std::optional<T>> ready_value(std::optional<record> r, std::string_view key) {
    if (!r) return op<std::optional<T>>(std::optional<T>());
    std::optional<T> v(std::in_place);
    read_into(r->value, *v, key);
    return op<std::optional<T>>(std::in_place, std::move(v));
  }
  template <class T>
  static std::optional<T> parse(std::optional<record> r, std::string_view key) {
    if (!r) return std::nullopt;
    std::optional<T> v(std::in_place);
    read_into(r->value, *v, key);
    return v;
  }
  template <class T>
  static task<std::optional<T>> get_slow(op<std::optional<record>> o, std::string key) {
    co_return parse<T>(co_await std::move(o), key);
  }
  template <class R>
  static task<void> drop(op<R> o) {
    (void)co_await std::move(o);
  }
  template <class R>
  task<std::vector<R>> query_rows(std::string sql, std::vector<sql_value> params, bool count = false) {
    if (count) check_placeholders(sql, params.size());
    auto r = co_await self().run(std::move(sql), std::move(params));
    std::vector<R> out;
    out.reserve(r.rows.size());
    for (std::size_t i = 0; i < r.rows.size(); ++i) out.push_back(rows::row_to<R>(r, i));
    co_return out;
  }
  template <class R>
  task<std::optional<R>> first_row(std::string sql, std::vector<sql_value> params, bool count = false) {
    if (count) check_placeholders(sql, params.size());
    auto r = co_await self().run(std::move(sql), std::move(params));
    if (r.rows.empty()) co_return std::nullopt;
    co_return rows::row_to<R>(r, 0);
  }
  template <class = void>
  task<std::int64_t> affected(std::string sql, std::vector<sql_value> params, bool count = false) {
    if (count) check_placeholders(sql, params.size());
    auto r = co_await self().run(std::move(sql), std::move(params));
    co_return r.affected;
  }
};

template <class P>
class static_database;

namespace detail {
struct no_engine {};
// Chosen lazily: naming P::space or sql_engine<P> for a provider without it is an error.
template <class P, bool = records_provider<P>>
struct space_of {
  using type = sql_space<sql_engine<P>>;  // records over the provider's SQL
};
template <class P>
struct space_of<P, true> {
  using type = typename P::space;
};
template <class P, bool = sql_provider<P>>
struct engine_of {
  using type = no_engine;
};
template <class P>
struct engine_of<P, true> {
  using type = sql_engine<P>;
};
}  // namespace detail

// The facade of a role from the config (c.db(), c.db("cache")): one indirect call per operation.
class database : public db_api<database> {
 public:
  // The facade of `role`, whose KV is the record space `kv` named `kv_space`; `kv_table` holds that
  // space's statements when it is a table of the role's SQL (a transaction then holds KV too).
  database(role_handle& role, any_records& kv, std::string kv_space, std::shared_ptr<const table_statements> kv_table) noexcept
      : role_(&role), sql_(role.sql()), kv_(&kv), kv_space_(std::move(kv_space)), kv_table_(std::move(kv_table)) {}
  database(const database&) = delete;
  database& operator=(const database&) = delete;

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

  inline bool has_sql() const noexcept { return sql_ != nullptr; }
  // The role's SQL binding, outside transactions; storage_error (unsupported) for a role without SQL.
  any_sql& sql();
  inline role_handle& role() noexcept { return *role_; }

  inline any_records& kv() {
    if (!kv_) [[unlikely]]
      no_kv();
    return *kv_;
  }

 private:
  template <class P>
  friend class static_database;
  database(database& outer, sql_tx& tx);  // the facade of a transaction (tx)
  [[noreturn]] static void no_kv();

  role_handle* role_;
  any_sql* sql_;
  sql_tx* tx_ = nullptr;  // inside tx: every statement goes here
  any_records* kv_;       // null inside a transaction of a role whose KV is not SQL
  std::string kv_space_;
  std::shared_ptr<const table_statements> kv_table_;
  // a transaction's own: the engine over its statements and the KV over that
  std::unique_ptr<tx_engine> tx_engine_;
  std::unique_ptr<any_records> tx_kv_;
};

// The facade of a role bound to provider type P in code (spec 4.5): the same calls, every one a
// direct call into P (its record space, or records over its SQL engine), no indirect call. tx,
// pipeline and migrate are the config facade's (a transaction's statements go through sql_tx anyway).
template <class P>
class static_database : public db_api<static_database<P>> {
  using space_type = typename detail::space_of<P>::type;
  static constexpr bool has_engine = sql_provider<P>;
  using engine_type = typename detail::engine_of<P>::type;

 public:
  // Throws config_error when `role` is another provider (its URL's scheme), or P opens record spaces
  // asynchronously (then use the config binding).
  static_database(std::string_view name, database& dyn) : dyn_(&dyn) {
    auto* h = dyn.role().template holder_as<P>();
    if (!h)
      throw config_error(std::format("storage role \"{}\" ({}:) is bound to {} in code: its URL names another provider",
                                     name, dyn.role().scheme(), std::meta::display_string_of(^^P)));
    p_ = &h->p;
    if constexpr (has_engine) engine_ = &h->sql_side.engine;
    if constexpr (records_provider<P>) {
      auto o = p_->open_space(space_spec{.name = dyn.kv_space_, .ttl = true});
      if (!o.await_ready())
        throw config_error(std::format("storage role \"{}\": {} opens record spaces asynchronously; bind it from the config",
                                       name, std::meta::display_string_of(^^P)));
      space_.emplace(o.await_resume());
    } else {
      space_.emplace(*engine_, dyn.kv_table_);
    }
  }
  static_database(const static_database&) = delete;
  static_database& operator=(const static_database&) = delete;

  inline space_type& kv() noexcept { return *space_; }
  // One statement on P's engine; storage_error (unsupported) for a provider without SQL.
  task<sql_result> run(std::string sql, std::vector<sql_value> params = {}) {
    if constexpr (has_engine)
      return engine_->query(std::move(sql), std::move(params));
    else
      throw storage_error(storage_errc::unsupported, std::format("{}: no SQL", std::meta::display_string_of(^^P)));
  }
  task<void> tx(std::move_only_function<task<void>(database&)> body) { return dyn_->tx(std::move(body)); }
  task<independent_results> pipeline(batch_mode mode, std::vector<sql_statement> statements) {
    return dyn_->pipeline(mode, std::move(statements));
  }
  task<void> migrate(std::vector<std::string> steps) { return dyn_->migrate(std::move(steps)); }

  P& provider() noexcept { return *p_; }
  engine_type& sql() noexcept
    requires has_engine
  {
    return *engine_;
  }
  database& dynamic() noexcept { return *dyn_; }

 private:
  database* dyn_;
  P* p_ = nullptr;
  engine_type* engine_ = nullptr;
  std::optional<space_type> space_;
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
  inline collections& cols() noexcept { return *cols_; }
  // The role bound to provider type P in code, made once per (role, P); config_error if the role's
  // URL names another provider.
  template <class P>
  inline static_database<P>& bound(std::string_view role) {
    auto key = std::pair(std::string(role), std::type_index(typeid(P)));
    auto it = bound_.find(key);
    if (it == bound_.end()) it = bound_.emplace(key, std::make_shared<static_database<P>>(role, db(role))).first;
    return *static_cast<static_database<P>*>(it->second.get());
  }

 private:
  shard_storage() = default;
  [[noreturn]] void unknown(std::string_view role) const;

  std::map<std::string, std::unique_ptr<role_handle>> by_url_;  // the owners; destroyed last
  std::map<std::string, role_handle*, std::less<>> roles_;
  std::unique_ptr<collections> cols_;
  std::map<std::string, std::unique_ptr<database>, std::less<>> dbs_;
  std::map<std::pair<std::string, std::type_index>, std::shared_ptr<void>> bound_;  // static_database<P>
};

// A role as a constructor parameter of a module or a service (spec 4.5), one object per shard:
// storage::role<"cache">& — bound from the config (database); storage::role<"cache", P>& — bound to
// provider type P in code (static_database<P>: direct calls; the role's URL must name P).
template <fixed_name N, class P = void>
class role {
 public:
  static constexpr std::string_view name = N.view();
  explicit role(shard_storage& s) : db_(&s.bound<P>(name)) {}
  static_database<P>& db() noexcept { return *db_; }
  static_database<P>* operator->() noexcept { return db_; }
  P& provider() noexcept { return db_->provider(); }

 private:
  static_database<P>* db_;
};
template <fixed_name N>
class role<N, void> {
 public:
  static constexpr std::string_view name = N.view();
  explicit role(shard_storage& s) : db_(&s.db(name)) {}
  database& db() noexcept { return *db_; }
  database* operator->() noexcept { return db_; }

 private:
  database* db_;
};

template <class T>
inline constexpr bool is_role = false;
template <fixed_name N, class P>
inline constexpr bool is_role<role<N, P>> = true;

}  // namespace cbot::storage
