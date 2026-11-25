export module cbot.storage.sql_store;
import std;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {

// How long a statement waits for the connection: sql_store's lease, and SQLite's own lock between
// the connections of several shards to one file.
inline constexpr std::chrono::milliseconds default_busy_timeout{30'000};

// One connection of a SQL driver. sql_store calls it one statement at a time (never two at once on
// one connection). A blocking driver (SQLite) runs its call in offload(); a native one waits with
// net::wait_fd.
class sql_backend {
 public:
  virtual ~sql_backend() = default;
  virtual task<sql_result> exec(std::string sql, std::vector<sql_value> params) = 0;
  virtual legacy_sql_kind dialect() const noexcept = 0;
  // Back to a clean idle state with no open transaction, after a statement was stopped half-way:
  // reconnect (a network driver), or roll back an open transaction (SQLite).
  virtual task<void> reset() = 0;
  // All or nothing (sql_database::pipeline); the default: BEGIN, each statement, COMMIT.
  virtual task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements);
};

// SQL database + KV store (table cbot_kv) over a pool of connections (`?pool=N`; one by default).
// Every statement leases a connection; a transaction holds its lease until it ends. A statement
// that waits longer than busy_timeout for a free connection throws storage_error.
class sql_store final : public sql_database, public kv_store {
 public:
  explicit sql_store(std::vector<std::unique_ptr<sql_backend>> pool);
  explicit sql_store(std::unique_ptr<sql_backend> b);
  ~sql_store() override;
  std::uint32_t capabilities() const noexcept override {
    return std::uint32_t(capability::ttl) | std::uint32_t(capability::cas);
  }

  // Creates/upgrades cbot_kv and, on shard 0 (one per process for a shared file), starts the purge of
  // expired keys in the store's own scope: it ends with the store.
  task<void> init();

  std::chrono::milliseconds busy_timeout = default_busy_timeout;  // waiting longer for the connection throws
  std::chrono::milliseconds slow_tx_warning{1'000};

  legacy_sql_kind dialect() const noexcept override { return pool_.front().b->dialect(); }
  task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override;
  task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) override;
  task<void> transaction(std::move_only_function<task<void>(sql_database&)> body) override;

  task<std::optional<std::string>> get(std::string key, kv_opts o = {}) override;
  task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts o = {}) override;
  task<bool> remove(std::string key, kv_opts o = {}) override;
  task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts o = {}) override;
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) override;
  task<std::optional<versioned>> get_versioned(std::string key, kv_opts o = {}) override;
  task<bool> compare_and_set(std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl = {},
                             kv_opts o = {}) override;

  // A transaction in steps, for a body that runs on another shard (cbot.storage.providers.shard_sql). The
  // caller picks `id` (unique per store). end_tx() for an id whose begin_tx() has not finished
  // makes that begin_tx() roll back at once: a rollback sent by a cancelled caller may arrive
  // while BEGIN still waits for the connection.
  task<void> begin_tx(std::uint64_t id);
  task<sql_result> tx_query(std::uint64_t id, std::string sql, std::vector<sql_value> params);
  // Unstoppable: it must run even while shard 0 stops, or the connection stays leased (or goes
  // back inside an open BEGIN).
  task<void> end_tx(std::uint64_t id, bool commit) { return detail::unstoppable(end_tx_body(id, commit)); }

 private:
  struct conn {
    std::unique_ptr<sql_backend> b;
    bool running = false;  // a statement is in flight; still set when its caller was stopped half-way
    bool broken = false;   // reset() before the next statement
  };
  // A leased connection: returned to the pool by the destructor.
  class lease {
   public:
    lease(sql_store& s, std::size_t i) : s_(&s), i_(i) {}
    lease(lease&& o) noexcept : s_(std::exchange(o.s_, nullptr)), i_(o.i_) {}
    lease& operator=(lease&&) = delete;
    ~lease();
    conn& c() const noexcept { return s_->pool_[i_]; }

   private:
    sql_store* s_;
    std::size_t i_;
  };
  struct tx_view;

  task<lease> acquire();
  task<void> end_tx_body(std::uint64_t id, bool commit);
  task<sql_result> run(conn& c, std::string sql, std::vector<sql_value> params);  // caller holds c's lease
  task<void> purge_expired();
  task<void> purge_loop();  // every 60 s, in tasks_

  // KV statements on a leased connection (directly or through a transaction)
  task<std::optional<std::string>> kv_get(conn& c, std::string key);
  task<void> kv_set(conn& c, std::string key, std::string json, std::chrono::seconds ttl);
  task<bool> kv_remove(conn& c, std::string key);
  task<std::vector<std::pair<std::string, std::string>>> kv_scan(conn& c, std::string prefix);
  task<std::int64_t> kv_incr(conn& c, std::string key, std::int64_t by);
  task<std::optional<versioned>> kv_get_versioned(conn& c, std::string key);
  task<bool> kv_compare_and_set(conn& c, std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl);

  std::vector<conn> pool_;
  std::vector<std::size_t> free_;  // indexes of idle connections
  semaphore slots_;                // one unit per idle connection; FIFO
  std::unordered_map<std::uint64_t, lease> open_tx_;  // begin_tx .. end_tx: each holds the lease
  std::unordered_set<std::uint64_t> ended_early_;     // end_tx came before its begin_tx finished
  struct tx_guard;
  // The purge loop and the ROLLBACK of stopped transactions. Last member: its tasks go first, while
  // the connection is still there.
  scope tasks_{scope::errors::log};
};

}  // namespace cbot::storage
