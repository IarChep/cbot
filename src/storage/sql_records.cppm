// Records over any SQL provider (spec 4.4): a table per space, every statement built once from the
// dialect's data (no `if postgres`), TTL by an expiry column and a purge on shard 0.
export module cbot.storage.sql_records;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;

export namespace cbot::storage {

// A space's statements, built once when it is opened.
struct record_statements {
  std::string table;
  bool returning = true;      // the dialect has RETURNING: put / add answer in one statement
  bool duplicate_key = false;  // ON DUPLICATE KEY UPDATE: create binds `now` three times
  std::string create_table, get, put, create, replace, remove, remove_version, add, scan, purge;
  std::string read_version, read_value, lock_value;  // without RETURNING: inside a transaction
  int scan_prefix_args = 1;   // how often scan binds the prefix
  std::uint32_t id = 0;       // the first statement id; statement k is id + k
};
// Throws storage_error (invalid) for a table name that is not [A-Za-z0-9_]+.
record_statements build_record_statements(const sql_dialect& d, std::string_view table);
std::int64_t unix_ms_now() noexcept;
// `value` is decimal integer text, as add() keeps it.
bool integer_text(std::string_view value) noexcept;

template <sql_provider P>
class sql_records {
 public:
  static constexpr capabilities caps{.ttl = true, .cas = true, .atomic_batch = true};

  class space {
   public:
    space(sql_engine<P>& e, std::shared_ptr<const record_statements> st) noexcept : e_(&e), st_(std::move(st)) {}

    op<std::optional<record>> get(std::string key, record_opts) { return do_get(std::move(key)); }
    op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts) {
      return do_put(std::move(key), std::move(value), ttl);
    }
    op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts) {
      return do_create(std::move(key), std::move(value), ttl);
    }
    op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl, record_opts) {
      return do_replace(std::move(key), std::move(value), expected, ttl);
    }
    op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts) {
      return do_remove(std::move(key), expected);
    }
    op<std::int64_t> add(std::string key, std::int64_t delta, record_opts) { return do_add(std::move(key), delta); }
    op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts) {
      return do_scan(std::move(prefix));
    }

   private:
    const record_statements& st() const noexcept { return *st_; }
    static sql_value expiry(std::chrono::milliseconds ttl) {
      return ttl.count() > 0 ? sql_value(unix_ms_now() + ttl.count()) : sql_value();
    }
    static std::int64_t version_now() { return std::int64_t(next_version(0)); }

    task<std::optional<record>> do_get(std::string key) {
      auto r = co_await e_->query(st().get, {std::move(key), unix_ms_now()}, st().id);
      if (r.rows.empty()) co_return std::nullopt;
      co_return record{std::get<std::string>(r.rows[0][0]), std::uint64_t(std::get<std::int64_t>(r.rows[0][1]))};
    }
    task<std::uint64_t> do_put(std::string key, std::string value, std::chrono::milliseconds ttl) {
      std::vector<sql_value> params{key, std::move(value), expiry(ttl), version_now()};
      if (st().returning) {
        auto r = co_await e_->query(st().put, std::move(params), st().id + 1);
        co_return std::uint64_t(std::get<std::int64_t>(r.rows.at(0).at(0)));
      }
      std::uint64_t v = 0;
      co_await e_->transaction(put_tx{st_, &key, &params, &v});
      co_return v;
    }
    struct put_tx {
      std::shared_ptr<const record_statements> st;
      std::string* key;
      std::vector<sql_value>* params;
      std::uint64_t* out;
      task<void> operator()(sql_tx& tx) { return run(tx, *st, *key, std::move(*params), *out); }
      static task<void> run(sql_tx& tx, const record_statements& st, std::string key, std::vector<sql_value> params,
                            std::uint64_t& out) {
        co_await tx.query(st.put, std::move(params));
        auto r = co_await tx.query(st.read_version, {std::move(key)});
        out = std::uint64_t(std::get<std::int64_t>(r.rows.at(0).at(0)));
      }
    };
    task<bool> do_create(std::string key, std::string value, std::chrono::milliseconds ttl) {
      auto now = unix_ms_now();
      std::vector<sql_value> params{std::move(key), std::move(value), expiry(ttl), version_now(), now};
      if (st().duplicate_key) {
        params.push_back(now);
        params.push_back(now);
      }
      auto r = co_await e_->query(st().create, std::move(params), st().id + 2);
      co_return r.affected > 0;
    }
    task<bool> do_replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl) {
      auto v = version_now();
      auto r = co_await e_->query(st().replace,
                                  {std::move(value), expiry(ttl), v, v, std::move(key), std::int64_t(expected), unix_ms_now()},
                                  st().id + 3);
      co_return r.affected == 1;
    }
    task<bool> do_remove(std::string key, std::optional<std::uint64_t> expected) {
      sql_result r;
      if (expected)
        r = co_await e_->query(st().remove_version, {std::move(key), unix_ms_now(), std::int64_t(*expected)}, st().id + 5);
      else
        r = co_await e_->query(st().remove, {std::move(key), unix_ms_now()}, st().id + 4);
      co_return r.affected > 0;
    }
    task<std::int64_t> do_add(std::string key, std::int64_t delta) {
      auto now = unix_ms_now();
      std::vector<sql_value> params{key, std::to_string(delta), version_now(), now, delta, now};
      std::string text;
      if (st().returning) {
        params.push_back(now);
        auto r = co_await e_->query(st().add, std::move(params), st().id + 6);
        if (r.rows.empty())
          throw storage_error(storage_errc::invalid, std::format("records '{}': add on a value that is not an integer", key));
        text = std::get<std::string>(r.rows[0][0]);
      } else {
        co_await e_->transaction(add_tx{st_, &key, &params, &text});
      }
      std::int64_t n = 0;
      std::from_chars(text.data(), text.data() + text.size(), n);
      co_return n;
    }
    struct add_tx {
      std::shared_ptr<const record_statements> st;
      std::string* key;
      std::vector<sql_value>* params;
      std::string* out;
      task<void> operator()(sql_tx& tx) { return run(tx, *st, *key, std::move(*params), *out); }
      // The row is locked first: its value is checked, then added to in place.
      static task<void> run(sql_tx& tx, const record_statements& st, std::string key, std::vector<sql_value> params,
                            std::string& out) {
        auto cur = co_await tx.query(st.lock_value, {key});
        if (!cur.rows.empty()) {
          auto& row = cur.rows[0];
          bool live = std::holds_alternative<std::monostate>(row[1]) || std::get<std::int64_t>(row[1]) > unix_ms_now();
          if (live && !integer_text(std::get<std::string>(row[0])))
            throw storage_error(storage_errc::invalid, std::format("records '{}': add on a value that is not an integer", key));
        }
        co_await tx.query(st.add, std::move(params));
        auto r = co_await tx.query(st.read_value, {std::move(key)});
        out = std::get<std::string>(r.rows.at(0).at(0));
      }
    };
    task<std::vector<std::pair<std::string, record>>> do_scan(std::string prefix) {
      std::vector<sql_value> params(std::size_t(st().scan_prefix_args), sql_value(prefix));
      params.push_back(unix_ms_now());
      auto r = co_await e_->query(st().scan, std::move(params), st().id + 7);
      std::vector<std::pair<std::string, record>> out;
      out.reserve(r.rows.size());
      for (auto& row : r.rows)
        out.emplace_back(std::get<std::string>(row[0]),
                         record{std::get<std::string>(row[1]), std::uint64_t(std::get<std::int64_t>(row[2]))});
      co_return out;
    }

    sql_engine<P>* e_;
    std::shared_ptr<const record_statements> st_;
  };

  explicit sql_records(sql_engine<P>& e) noexcept : e_(&e) {}
  sql_records(const sql_records&) = delete;
  sql_records& operator=(const sql_records&) = delete;
  ~sql_records() { tasks_.request_stop(); }

  op<space> open_space(space_spec s) { return open(std::move(s)); }

 private:
  task<space> open(space_spec s) {
    auto it = spaces_.find(s.name);
    if (it == spaces_.end()) {
      auto st = std::make_shared<const record_statements>(build_record_statements(P::dialect, s.name));
      co_await e_->query(st->create_table);
      it = spaces_.emplace(s.name, std::move(st)).first;
      if (shard_id() == 0) tasks_.spawn(purge_loop(it->second));  // several shards share one database
    }
    co_return space(*e_, it->second);
  }
  task<void> purge_loop(std::shared_ptr<const record_statements> st) {
    for (;;) {
      co_await sleep(std::chrono::seconds(60));
      std::exception_ptr failed;
      try {
        co_await e_->query(st->purge, {unix_ms_now()});
      } catch (...) {
        failed = std::current_exception();
      }
      if (failed) log::exception(failed);
    }
  }

  sql_engine<P>* e_;
  std::map<std::string, std::shared_ptr<const record_statements>> spaces_;
  scope tasks_{scope::errors::log};  // purge loops; last member
};

}  // namespace cbot::storage
