export module cbot.storage.sql_store;
import std;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {

// A blocking SQL driver (SQLite, libpq). sql_store calls it on the thread pool, one call at a time.
class sql_backend {
 public:
  virtual ~sql_backend() = default;
  virtual sql_result exec(const std::string& sql, const std::vector<sql_value>& params) = 0;
  virtual bool is_postgres() const noexcept = 0;  // the only dialect switch
};

// SQL database + KV store (table cbot_kv) over one connection. Every statement leases the
// connection; a transaction holds the lease until it ends, so statements issued outside it wait.
class sql_store final : public sql_database, public kv_store, public std::enable_shared_from_this<sql_store> {
 public:
  explicit sql_store(std::unique_ptr<sql_backend> b);
  ~sql_store() override;

  // Creates/upgrades cbot_kv and starts the purge of expired keys (stops when the store is destroyed).
  task<void> init();

  std::chrono::milliseconds busy_timeout{30'000};  // waiting longer for the connection throws
  std::chrono::milliseconds slow_tx_warning{1'000};

  task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override;
  task<void> transaction(std::move_only_function<task<void>(sql_database&)> body) override;

  task<std::optional<std::string>> get(std::string key, kv_opts o = {}) override;
  task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts o = {}) override;
  task<bool> remove(std::string key, kv_opts o = {}) override;
  task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts o = {}) override;
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) override;

  // A transaction in steps, for a body that runs on another shard (cbot.storage.shard_sql). The
  // caller picks `id` (unique per store). end_tx() for an id whose begin_tx() has not finished
  // makes that begin_tx() roll back at once: a rollback sent by a cancelled caller may arrive
  // while BEGIN still waits for the connection.
  task<void> begin_tx(std::uint64_t id);
  task<sql_result> tx_query(std::uint64_t id, std::string sql, std::vector<sql_value> params);
  task<void> end_tx(std::uint64_t id, bool commit);

 private:
  // shortcut: a pool of one connection; a real pool (postgres ?pool=N) replaces acquire() only.
  class lease {
   public:
    explicit lease(sql_store& s) : s_(&s) {}
    lease(lease&& o) noexcept : s_(std::exchange(o.s_, nullptr)) {}
    lease& operator=(lease&&) = delete;
    ~lease();

   private:
    sql_store* s_;
  };
  struct tx_view;

  task<lease> acquire();
  task<sql_result> run(std::string sql, std::vector<sql_value> params);  // caller holds the lease
  task<void> purge_expired();

  // KV statements; the caller holds the lease (directly or through a transaction)
  task<std::optional<std::string>> kv_get(std::string key);
  task<void> kv_set(std::string key, std::string json, std::chrono::seconds ttl);
  task<bool> kv_remove(std::string key);
  task<std::vector<std::pair<std::string, std::string>>> kv_scan(std::string prefix);
  task<std::int64_t> kv_incr(std::string key, std::int64_t by);

  std::unique_ptr<sql_backend> backend_;
  async_mutex conn_;  // FIFO: a released lease goes to exactly one waiter
  std::unordered_map<std::uint64_t, lease> open_tx_;  // begin_tx .. end_tx: each holds the lease
  std::unordered_set<std::uint64_t> ended_early_;     // end_tx came before its begin_tx finished
};

}  // namespace cbot::storage
