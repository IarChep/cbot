// The SQL engine (spec 4.3): one per shard and SQL role, over a provider's connections. Short
// atomic transactions, batches in two explicit modes, statements in the dialect's placeholder
// style. any_sql: the config binding (one indirect call per user operation, spec 4.5).
// Coroutine bodies of non-template code live in sql.cpp (GCC 16, "Bad file data"); the class
// templates below use named coroutines only (lambda coroutines in an interface break GCC 16).
export module cbot.storage.sql;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.storage.pool;

export namespace cbot::storage {

// `?` -> `$1, $2, ...` outside '...' and "..." for a dollar dialect; the text unchanged otherwise.
std::string rewrite_placeholders(std::string_view sql, const sql_dialect& d);

// The statements of one transaction (the body's argument).
class sql_tx {
 public:
  virtual ~sql_tx() = default;
  virtual task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) = 0;
  // Nested transactions are not supported: throws storage_error (invalid).
  task<void> transaction(std::move_only_function<task<void>(sql_tx&)> body);
};
using tx_body = std::move_only_function<task<void>(sql_tx&)>;

// Runs statements one by one on `tx`; a failing one throws storage_error "statement N: ..." with its class.
task<std::vector<sql_result>> run_statements(sql_tx& tx, std::vector<sql_statement> statements);

// The statements of an open transaction as an engine (query, transaction), for the code written over
// one (sql_table, sql_space): a transaction inside it runs on the same one.
class tx_engine {
 public:
  explicit tx_engine(sql_tx& tx) noexcept : tx_(&tx) {}
  inline task<sql_result> query(std::string sql, std::vector<sql_value> params = {}, std::uint32_t = 0) {
    return tx_->query(std::move(sql), std::move(params));
  }
  task<void> transaction(tx_body body);

 private:
  sql_tx* tx_;
};

// Each statement on its own (no transaction): one result or error per statement.
using independent_results = std::vector<std::expected<sql_result, storage_error>>;

template <sql_provider P>
class sql_engine {
  using C = typename P::connection;
  using lease = typename pool<C>::lease;

 public:
  sql_engine(P p, std::size_t pool_size) : p_(std::move(p)), pool_(pool_size, [this] { return p_.connect(); }) {}
  sql_engine(const sql_engine&) = delete;
  sql_engine& operator=(const sql_engine&) = delete;
  ~sql_engine() { tasks_.request_stop(); }

  static constexpr const sql_dialect& dialect() noexcept { return P::dialect; }
  P& provider() noexcept { return p_; }
  pool<C>& connections() noexcept { return pool_; }
  std::chrono::milliseconds slow_tx_warning{1'000};

  // One statement on a leased connection. `id` != 0: a stable statement the connection may keep prepared.
  // The pool's retry task itself (no frame of this call's own): the statement lives in its functor.
  task<sql_result> query(std::string sql, std::vector<sql_value> params = {}, std::uint32_t id = 0) {
    return with_retry(pool_, false, owned_exec{in_dialect(std::move(sql)), id, std::move(params)});
  }

  // Committed if `body` returns, rolled back (and rethrown) if it throws, rolled back if stopped.
  task<void> transaction(tx_body body) {
    co_await detail::mark_transaction();  // ask() below this frame throws (storage spec 7.2)
    auto l = co_await pool_.acquire();
    auto started = cbot::now();
    co_await l.run(exec_fn{P::dialect.begin, 0, {}});
    guard g{*this, l};
    view v{*this, l};
    std::exception_ptr failure;
    try {
      co_await body(v);
    } catch (...) {
      failure = std::current_exception();
    }
    g.armed = false;  // from here on nothing suspends before the unstoppable COMMIT/ROLLBACK starts
    co_await detail::unstoppable(end(l, failure == nullptr));
    auto held = std::chrono::duration_cast<std::chrono::milliseconds>(cbot::now() - started);
    if (held > slow_tx_warning)
      log::warn("a transaction held the database for {}; every other query waited (no network calls inside db.tx)", held);
    if (failure) std::rethrow_exception(failure);
  }

  // All or nothing: a failing statement throws "statement N: ..." and none stays applied. A
  // connection with pipeline mode sends them without waiting for each answer (one round trip).
  task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) {
    if constexpr (P::dialect.supports_pipeline && has_pipeline) {
      std::vector<std::string> texts;
      std::vector<std::vector<sql_value>> params;
      texts.reserve(statements.size());
      params.reserve(statements.size());
      for (auto& s : statements) {
        texts.push_back(in_dialect(std::move(s.sql)));
        params.push_back(std::move(s.params));
      }
      auto refs = refs_of(texts);
      co_return co_await with_retry(pool_, false, pipeline_fn{refs, params});
    } else {
      std::vector<sql_result> out;
      co_await transaction(batch_body{&statements, &out});
      co_return out;
    }
  }

  // Each statement on its own: one result per statement; a failing one does not undo the others.
  task<independent_results> pipeline_independent(std::vector<sql_statement> statements) {
    independent_results out;
    out.reserve(statements.size());
    for (auto& s : statements) {
      std::optional<sql_result> r;
      std::optional<storage_error> err;
      try {
        r = co_await query(std::move(s.sql), std::move(s.params));
      } catch (const storage_error& e) {
        err = e;
      }
      if (r)
        out.emplace_back(std::move(*r));
      else
        out.emplace_back(std::unexpected(std::move(*err)));
    }
    co_return out;
  }

 private:
  struct exec_fn {
    std::string_view text;
    std::uint32_t id;
    std::span<const sql_value> params;
    op<sql_result> operator()(C& c) const { return c.exec(statement_ref{text, id}, params); }
  };
  // A statement that owns its text and parameters (a retry runs it again).
  struct owned_exec {
    std::string text;
    std::uint32_t id;
    std::vector<sql_value> params;
    op<sql_result> operator()(C& c) const { return c.exec(statement_ref{text, id}, params); }
  };
  static constexpr bool has_pipeline = requires(C& c, std::span<const statement_ref> r, std::span<const std::vector<sql_value>> p) {
    { c.pipeline(r, p) } -> std::same_as<op<std::vector<sql_result>>>;
  };
  struct pipeline_fn {
    std::span<const statement_ref> refs;
    std::span<const std::vector<sql_value>> params;
    op<std::vector<sql_result>> operator()(C& c) const { return c.pipeline(refs, params); }
  };
  static std::vector<statement_ref> refs_of(const std::vector<std::string>& texts) {
    std::vector<statement_ref> out(texts.size());
    for (std::size_t i = 0; i < texts.size(); ++i) out[i].text = texts[i];
    return out;
  }
  struct batch_body {
    std::vector<sql_statement>* statements;
    std::vector<sql_result>* out;
    task<void> operator()(sql_tx& tx) { return fill(tx, *statements, *out); }
    static task<void> fill(sql_tx& tx, std::vector<sql_statement>& st, std::vector<sql_result>& out) {
      out = co_await run_statements(tx, std::move(st));
    }
  };
  struct view final : sql_tx {
    sql_engine& e;
    lease& l;
    view(sql_engine& en, lease& le) : e(en), l(le) {}
    task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override {
      return e.on_lease(l, std::move(sql), std::move(params));
    }
  };
  // A transaction whose frame is destroyed (its body was stopped) must not hand the connection back
  // inside an open BEGIN: the lease goes to a ROLLBACK task in the engine's own scope.
  struct guard {
    sql_engine& e;
    lease& l;
    bool armed = true;
    ~guard() {
      if (armed) e.tasks_.spawn(detail::unstoppable(rollback_held(std::move(l))));
    }
  };

  std::string in_dialect(std::string sql) const {
    if constexpr (P::dialect.placeholders == sql_dialect::placeholder_style::dollar)
      return rewrite_placeholders(sql, P::dialect);
    else
      return sql;
  }
  task<sql_result> on_lease(lease& l, std::string sql, std::vector<sql_value> params) {
    auto text = in_dialect(std::move(sql));
    co_return co_await l.run(exec_fn{text, 0, params});
  }
  task<void> end(lease& l, bool commit) {
    if (l.lost()) {
      if (commit) throw storage_error(storage_errc::unknown_outcome, "the connection was lost inside the transaction");
      co_return;  // the server ends the transaction with the session
    }
    co_await l.run(exec_fn{commit ? P::dialect.commit : P::dialect.rollback, 0, {}});
  }
  // `held` keeps the connection leased until the ROLLBACK ran. A connection stopped half-way through
  // a statement cannot take another one: its reset (on the next lease) ends the transaction instead.
  static task<void> rollback_held(lease held) {
    if (!held.in_exchange() && !held.lost()) co_await held.run(exec_fn{P::dialect.rollback, 0, {}});
  }

  P p_;
  pool<C> pool_;
  // ROLLBACKs of stopped transactions. Last member: its tasks go first, while the pool is still there.
  scope tasks_{scope::errors::log};
};

// The config binding of a SQL role: the engine's provider type is chosen at start, the call goes
// through one indirect call per operation (vtable: the fastest of the measured ways, spec 4.5).
class any_sql {
 public:
  struct iface {
    virtual ~iface() = default;
    virtual const sql_dialect& dialect() const noexcept = 0;
    virtual task<sql_result> query(std::string sql, std::vector<sql_value> params, std::uint32_t id) = 0;
    virtual task<void> transaction(tx_body body) = 0;
    virtual task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) = 0;
    virtual task<independent_results> pipeline_independent(std::vector<sql_statement> statements) = 0;
    virtual void set_busy_timeout(std::chrono::milliseconds t) noexcept = 0;
  };
  inline explicit any_sql(std::unique_ptr<iface> i) noexcept : i_(std::move(i)) {}

  inline const sql_dialect& dialect() const noexcept { return i_->dialect(); }
  inline task<sql_result> query(std::string sql, std::vector<sql_value> params = {}, std::uint32_t id = 0) {
    return i_->query(std::move(sql), std::move(params), id);
  }
  inline task<void> transaction(tx_body body) { return i_->transaction(std::move(body)); }
  inline task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) {
    return i_->pipeline(std::move(statements));
  }
  inline task<independent_results> pipeline_independent(std::vector<sql_statement> statements) {
    return i_->pipeline_independent(std::move(statements));
  }
  // How long a statement waits for a free connection before storage_error (timeout).
  inline void set_busy_timeout(std::chrono::milliseconds t) noexcept { i_->set_busy_timeout(t); }

 private:
  std::unique_ptr<iface> i_;
};

// Not owning: the engine outlives the adapter.
template <sql_provider P>
any_sql make_any_sql(sql_engine<P>& e) {
  struct impl final : any_sql::iface {
    sql_engine<P>& e;
    inline explicit impl(sql_engine<P>& en) : e(en) {}
    inline const sql_dialect& dialect() const noexcept override { return P::dialect; }
    inline task<sql_result> query(std::string sql, std::vector<sql_value> params, std::uint32_t id) override {
      return e.query(std::move(sql), std::move(params), id);
    }
    inline task<void> transaction(tx_body body) override { return e.transaction(std::move(body)); }
    inline task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) override {
      return e.pipeline(std::move(statements));
    }
    inline task<independent_results> pipeline_independent(std::vector<sql_statement> statements) override {
      return e.pipeline_independent(std::move(statements));
    }
    inline void set_busy_timeout(std::chrono::milliseconds t) noexcept override { e.connections().busy_timeout = t; }
  };
  return any_sql(std::make_unique<impl>(e));
}

}  // namespace cbot::storage
