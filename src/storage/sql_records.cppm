// Tables of keyed, versioned rows over any SQL provider (spec 4.4, 5.2): records (one text value
// column) and the collections' row types (a column per field) share one statement builder — every
// statement built once from the dialect's data (no `if postgres`), TTL by an expiry column and a
// purge on shard 0.
export module cbot.storage.sql_records;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;

export namespace cbot::storage {

struct column_def {
  std::string name;
  std::string type;  // the dialect's type name
  bool nullable = false;
  bool key = false;  // the primary key
};

// A table's statements, built once when it is opened.
struct table_statements {
  std::string table;
  bool returning = true;       // the dialect has RETURNING: put / add answer in one statement
  bool duplicate_key = false;  // ON DUPLICATE KEY UPDATE: create binds `now` once per assignment
  std::size_t values = 1;      // value columns
  bool text_key = true;        // scan needs a text key
  std::string create_table, get, put, create, replace, remove, remove_version, add, scan, purge;
  std::string get_many;  // "SELECT ... WHERE <live> AND key IN (": the caller adds "?, ?, ...)"
  std::string read_version, read_value, lock_value;  // without RETURNING: inside a transaction
  int scan_prefix_args = 1;  // how often scan binds the prefix
  int create_now_args = 1;   // how often create binds `now`
  std::uint32_t id = 0;      // the first statement id; statement k is id + k
  std::vector<column_def> columns;  // every column the statements use, the key first
};
// Throws storage_error (invalid) for a table or column name that is not [A-Za-z0-9_]+.
table_statements build_table_statements(const sql_dialect& d, std::string_view table, std::string_view key_column,
                                        std::string_view key_type, std::span<const column_def> values);
// A records table: (key TEXT, value TEXT, expires_at, version).
table_statements build_record_statements(const sql_dialect& d, std::string_view table);
inline std::int64_t unix_ms_now() noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// ---- schema from types (spec 6) ----

// A column as the database reports it (sql_dialect::columns_query).
struct found_column {
  std::string name, type;
  bool nullable = false, key = false;
};
// What opening a table does: statements to run, or why the start fails (with the SQL to migrate).
struct schema_plan {
  std::vector<std::string> run;
  std::string error;
};
// `found` is empty when the table is missing. Columns of the table that the statements do not use are
// not an error. `what` names the owner in errors ("collections.users").
schema_plan plan_schema(const sql_dialect& d, const table_statements& st, std::span<const found_column> found,
                        schema_mode mode, std::string_view what);
std::vector<found_column> found_columns(const sql_result& r);
schema_mode schema_mode_of(std::string_view s, std::string_view what);  // "create" | "validate" | "off"

// Checks a table against its statements and creates or extends it (by `mode`); throws config_error.
// Several shards may open the same table at once: a failed change is re-planned while each new plan
// is shorter than the last (another opener made part of it: two columns, two winners); a failure
// with no such progress is real and is thrown.
template <class E>
task<void> apply_schema(E& e, const sql_dialect& d, const table_statements& st, schema_mode mode, std::string what) {
  if (mode == schema_mode::off) co_return;
  if (d.columns_query.empty()) {  // a dialect that cannot list columns: create only
    if (mode == schema_mode::validate)
      throw config_error(std::format("{}.schema \"validate\": the provider's dialect cannot list columns (columns_query)", what));
    co_await e.query(std::string(st.create_table));
    co_return;
  }
  for (std::size_t last = std::numeric_limits<std::size_t>::max();;) {
    std::vector<sql_value> table;  // named: a braced temporary in a looping coroutine is an ICE in GCC 16
    table.emplace_back(st.table);
    auto r = co_await e.query(std::string(d.columns_query), std::move(table));
    auto found = found_columns(r);
    auto plan = plan_schema(d, st, found, mode, what);
    if (!plan.error.empty()) throw config_error(std::move(plan.error));
    auto steps = plan.run.size();
    std::exception_ptr failed;
    try {
      for (auto& s : plan.run) co_await e.query(std::move(s));
    } catch (const storage_error&) {
      failed = std::current_exception();
    }
    if (!failed) co_return;
    if (steps >= last) std::rethrow_exception(failed);  // nobody else moved the table on: a real failure
    last = steps;
  }
}
// `value` is decimal integer text, as add() keeps it.
bool integer_text(std::string_view value) noexcept;

// The operations on one such table, over an engine E (sql_engine<P>, or any_sql for the config
// binding): both have query(sql, params, id) and transaction(body).
template <class E>
class sql_table {
 public:
  struct row {
    std::vector<sql_value> values;
    std::uint64_t version = 0;
  };
  sql_table(E& e, std::shared_ptr<const table_statements> st) noexcept : e_(&e), st_(std::move(st)) {}

  task<std::optional<row>> get(sql_value key) { return get_as<row>(std::move(key), std::identity{}); }
  // A row as Out (conv(row)), in this one frame: a caller converting the row needs none of its own.
  template <class Out, class Conv>
  task<std::optional<Out>> get_as(sql_value key, Conv conv) {
    std::vector<sql_value> params;
    params.reserve(2);
    params.push_back(std::move(key));
    params.push_back(unix_ms_now());
    auto r = co_await e_->query(st().get, std::move(params), st().id);
    if (r.rows.empty()) co_return std::nullopt;
    co_return Out(conv(to_row(std::move(r.rows[0]), 0)));
  }
  task<std::uint64_t> put(sql_value key, std::vector<sql_value> values, std::chrono::milliseconds ttl) {
    std::vector<sql_value> params;
    params.reserve(values.size() + 3);
    params.push_back(key);
    for (auto& v : values) params.push_back(std::move(v));
    params.push_back(expiry(ttl));
    params.push_back(version_now());
    if (st().returning) {
      auto r = co_await e_->query(st().put, std::move(params), st().id + 1);
      co_return std::uint64_t(std::get<std::int64_t>(r.rows.at(0).at(0)));
    }
    std::uint64_t v = 0;
    co_await e_->transaction(put_tx{st_, &key, &params, &v});
    co_return v;
  }
  task<bool> create(sql_value key, std::vector<sql_value> values, std::chrono::milliseconds ttl) {
    std::vector<sql_value> params;
    params.push_back(std::move(key));
    for (auto& v : values) params.push_back(std::move(v));
    params.push_back(expiry(ttl));
    params.push_back(version_now());
    auto now = unix_ms_now();
    for (int i = 0; i < st().create_now_args; ++i) params.push_back(now);
    auto r = co_await e_->query(st().create, std::move(params), st().id + 2);
    co_return r.affected > 0;
  }
  task<bool> replace(sql_value key, std::vector<sql_value> values, std::uint64_t expected, std::chrono::milliseconds ttl) {
    auto v = version_now();
    std::vector<sql_value> params;
    for (auto& x : values) params.push_back(std::move(x));
    params.push_back(expiry(ttl));
    params.push_back(v);
    params.push_back(v);
    params.push_back(std::move(key));
    params.push_back(std::int64_t(expected));
    params.push_back(unix_ms_now());
    auto r = co_await e_->query(st().replace, std::move(params), st().id + 3);
    co_return r.affected == 1;
  }
  task<bool> remove(sql_value key, std::optional<std::uint64_t> expected) {
    sql_result r;
    if (expected)
      r = co_await e_->query(st().remove_version, {std::move(key), unix_ms_now(), std::int64_t(*expected)}, st().id + 5);
    else
      r = co_await e_->query(st().remove, {std::move(key), unix_ms_now()}, st().id + 4);
    co_return r.affected > 0;
  }
  // One text value holding decimal integer text (records): atomic add; absent counts as 0.
  task<std::int64_t> add(sql_value key, std::int64_t delta) {
    auto now = unix_ms_now();
    std::vector<sql_value> params{key, std::to_string(delta), version_now(), now, delta, now};
    std::string text;
    if (st().returning) {
      params.push_back(now);
      auto r = co_await e_->query(st().add, std::move(params), st().id + 6);
      if (r.rows.empty()) throw not_integer(key);
      text = std::get<std::string>(r.rows[0][0]);
    } else {
      co_await e_->transaction(add_tx{st_, &key, &params, &text});
    }
    std::int64_t n = 0;
    std::from_chars(text.data(), text.data() + text.size(), n);
    co_return n;
  }
  // The live rows of these keys, each with its key cell (absent keys are missing), in chunks of
  // get_many_chunk keys: a full chunk is one prepared statement, the last one is not kept.
  static constexpr std::size_t get_many_chunk = 256;
  task<std::vector<std::pair<sql_value, row>>> get_many(std::vector<sql_value> keys) {
    std::vector<std::pair<sql_value, row>> out;
    for (std::size_t at = 0; at < keys.size(); at += get_many_chunk) {
      auto n = std::min(get_many_chunk, keys.size() - at);
      std::string sql = st().get_many;
      for (std::size_t i = 0; i < n; ++i) sql += i ? ", ?" : "?";
      sql += ')';
      std::vector<sql_value> params;
      params.reserve(n + 1);
      params.push_back(unix_ms_now());
      for (std::size_t i = 0; i < n; ++i) params.push_back(std::move(keys[at + i]));
      auto r = co_await e_->query(std::move(sql), std::move(params), n == get_many_chunk ? st().id + 8 : 0);
      for (auto& rw : r.rows) {
        auto key = std::move(rw[0]);
        out.emplace_back(std::move(key), to_row(std::move(rw), 1));
      }
    }
    co_return out;
  }
  // Rows whose text key starts with `prefix`, by key (an integer key: every row, its key as decimal text; collection::scan(prefix) needs a text key).
  task<std::vector<std::pair<std::string, row>>> scan(std::string prefix) {
    std::vector<sql_value> params(std::size_t(st().scan_prefix_args), sql_value(prefix));
    params.push_back(unix_ms_now());
    auto r = co_await e_->query(st().scan, std::move(params), st().id + 7);
    std::vector<std::pair<std::string, row>> out;
    out.reserve(r.rows.size());
    for (auto& rw : r.rows) {
      auto k = std::holds_alternative<std::int64_t>(rw[0]) ? std::to_string(std::get<std::int64_t>(rw[0])) : std::get<std::string>(rw[0]);
      out.emplace_back(std::move(k), to_row(std::move(rw), 1));
    }
    co_return out;
  }

 private:
  const table_statements& st() const noexcept { return *st_; }
  static sql_value expiry(std::chrono::milliseconds ttl) {
    return ttl.count() > 0 ? sql_value(unix_ms_now() + ttl.count()) : sql_value();
  }
  static std::int64_t version_now() { return std::int64_t(next_version(0)); }
  static storage_error not_integer(const sql_value& key) {
    auto* k = std::get_if<std::string>(&key);
    return storage_error(storage_errc::invalid, std::format("records '{}': add on a value that is not an integer", k ? *k : ""));
  }
  row to_row(std::vector<sql_value> cells, std::size_t first) const {
    row out;
    out.values.assign(std::make_move_iterator(cells.begin() + std::ptrdiff_t(first)),
                      std::make_move_iterator(cells.begin() + std::ptrdiff_t(first + st().values)));
    out.version = std::uint64_t(std::get<std::int64_t>(cells[first + st().values]));
    return out;
  }

  struct put_tx {
    std::shared_ptr<const table_statements> st;
    sql_value* key;
    std::vector<sql_value>* params;
    std::uint64_t* out;
    task<void> operator()(sql_tx& tx) { return run(tx, *st, *key, std::move(*params), *out); }
    static task<void> run(sql_tx& tx, const table_statements& st, sql_value key, std::vector<sql_value> params,
                          std::uint64_t& out) {
      co_await tx.query(st.put, std::move(params));
      auto r = co_await tx.query(st.read_version, {std::move(key)});
      out = std::uint64_t(std::get<std::int64_t>(r.rows.at(0).at(0)));
    }
  };
  struct add_tx {
    std::shared_ptr<const table_statements> st;
    sql_value* key;
    std::vector<sql_value>* params;
    std::string* out;
    task<void> operator()(sql_tx& tx) { return run(tx, *st, *key, std::move(*params), *out); }
    // The row is locked first: its value is checked, then added to in place.
    static task<void> run(sql_tx& tx, const table_statements& st, sql_value key, std::vector<sql_value> params,
                          std::string& out) {
      auto cur = co_await tx.query(st.lock_value, {key});
      if (!cur.rows.empty()) {
        auto& rw = cur.rows[0];
        bool live = std::holds_alternative<std::monostate>(rw[1]) || std::get<std::int64_t>(rw[1]) > unix_ms_now();
        if (live && !integer_text(std::get<std::string>(rw[0]))) throw not_integer(key);
      }
      co_await tx.query(st.add, std::move(params));
      auto r = co_await tx.query(st.read_value, {std::move(key)});
      out = std::get<std::string>(r.rows.at(0).at(0));
    }
  };

  E* e_;
  std::shared_ptr<const table_statements> st_;
};

// A record space over one SQL table of record statements (key, value text, expires_at, version), on
// an engine E: sql_engine<P>, or tx_engine for the statements of an open transaction.
template <class E>
class sql_space {
 public:
  sql_space(E& e, std::shared_ptr<const table_statements> st) noexcept : t_(e, std::move(st)) {}

  op<std::optional<record>> get(std::string key, record_opts) { return t_.template get_as<record>(std::move(key), to_record); }
  op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts) {
    return t_.put(std::move(key), one(std::move(value)), ttl);
  }
  op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts) {
    return t_.create(std::move(key), one(std::move(value)), ttl);
  }
  op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl, record_opts) {
    return t_.replace(std::move(key), one(std::move(value)), expected, ttl);
  }
  op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts) {
    return t_.remove(std::move(key), expected);
  }
  op<std::int64_t> add(std::string key, std::int64_t delta, record_opts) { return t_.add(std::move(key), delta); }
  op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts) { return do_scan(std::move(prefix)); }

 private:
  static std::vector<sql_value> one(std::string v) {
    std::vector<sql_value> out;
    out.emplace_back(std::move(v));
    return out;
  }
  // A row of a records table as a record (one text value).
  static record to_record(typename sql_table<E>::row&& r) {
    return record{std::get<std::string>(std::move(r.values[0])), r.version};
  }
  task<std::vector<std::pair<std::string, record>>> do_scan(std::string prefix) {
    auto rows = co_await t_.scan(std::move(prefix));
    std::vector<std::pair<std::string, record>> out;
    out.reserve(rows.size());
    for (auto& [k, r] : rows) out.emplace_back(std::move(k), record{std::get<std::string>(r.values[0]), r.version});
    co_return out;
  }
  sql_table<E> t_;
};

// Records over SQL: a records_provider for any sql_provider.
template <sql_provider P>
class sql_records {
 public:
  static constexpr capabilities caps{.ttl = true, .cas = true, .atomic_batch = true};

  using space = sql_space<sql_engine<P>>;

  explicit sql_records(sql_engine<P>& e) noexcept : e_(&e) {}
  sql_records(const sql_records&) = delete;
  sql_records& operator=(const sql_records&) = delete;
  ~sql_records() { tasks_.request_stop(); }

  op<space> open_space(space_spec s) { return open(std::move(s)); }

 private:
  task<space> open(space_spec s) {
    auto it = spaces_.find(s.name);
    if (it == spaces_.end()) {
      auto st = std::make_shared<const table_statements>(build_record_statements(P::dialect, s.name));
      co_await apply_schema(*e_, P::dialect, *st, s.schema, std::format("records table {}", s.name));
      it = spaces_.emplace(s.name, std::move(st)).first;
      if (shard_id() == 0) tasks_.spawn(purge_loop(*e_, it->second));  // several shards share one database
    }
    co_return space(*e_, it->second);
  }

  sql_engine<P>* e_;
  std::map<std::string, std::shared_ptr<const table_statements>> spaces_;
  scope tasks_{scope::errors::log};  // purge loops; last member
};

// Deletes the expired rows of a table every 60 s (a task of the table's owner).
template <class E>
task<void> purge_loop(E& e, std::shared_ptr<const table_statements> st) {
  for (;;) {
    co_await sleep(std::chrono::seconds(60));
    std::exception_ptr failed;
    try {
      co_await e.query(st->purge, {unix_ms_now()});
    } catch (...) {
      failed = std::current_exception();
    }
    if (failed) log::exception(failed);
  }
}

}  // namespace cbot::storage
