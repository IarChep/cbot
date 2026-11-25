module cbot.storage.providers.shard_sql;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.sql_store;

namespace cbot::storage {

namespace {

// The store lives as long as shard 0's database, which outlives every shard, so the remote side
// gets its address as a number (on_shard rejects pointers).
sql_store& at(std::uintptr_t p) { return *reinterpret_cast<sql_store*>(p); }

std::uint64_t next_tx_id() {
  static std::atomic<std::uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

class shard0_sql final : public sql_database {
 public:
  explicit shard0_sql(std::shared_ptr<sql_store> s) : s_(std::move(s)) {}
  legacy_sql_kind dialect() const noexcept override { return s_->dialect(); }  // fixed at open: safe from any shard

  task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override {
    co_return co_await on_shard(
        0, [](std::uintptr_t p, std::string q, std::vector<sql_value> v) { return at(p).query(std::move(q), std::move(v)); },
        addr(), std::move(sql), std::move(params));
  }

  task<void> transaction(std::move_only_function<task<void>(sql_database&)> body) override {
    // Rolls back on shard 0 unless the transaction committed: a failing body, and a stopped one
    // (its frame is destroyed, no code after the await runs). Posted, not awaited: it must reach
    // shard 0 even from a stopped frame. A rollback that overtakes its BEGIN is handled by end_tx.
    struct rollback_guard {
      std::uintptr_t store;
      std::uint64_t id;
      bool armed = true;
      ~rollback_guard() {
        if (armed) post_to_shard(0, [](std::uintptr_t p, std::uint64_t i) { return at(p).end_tx(i, false); }, store, id);
      }
    };
    rollback_guard guard{addr(), next_tx_id()};
    if ((co_await this_stop_token()).stop_requested()) {  // stopped: on_shard below would not even start
      guard.armed = false;
      co_await just_stopped();
    }
    try {
      co_await on_shard(0, [](std::uintptr_t p, std::uint64_t i) { return at(p).begin_tx(i); }, addr(), guard.id);
    } catch (...) {
      guard.armed = false;  // BEGIN failed: nothing to roll back
      throw;
    }
    tx_view tx(*this, guard.id);
    co_await body(tx);
    guard.armed = false;
    co_await on_shard(0, [](std::uintptr_t p, std::uint64_t i) { return at(p).end_tx(i, true); }, addr(), guard.id);
  }

 private:
  // A transaction's statements. Not a kv_store: KV inside db.tx goes to the memory store.
  struct tx_view final : sql_database {
    shard0_sql& s;
    std::uint64_t id;
    tx_view(shard0_sql& owner, std::uint64_t i) : s(owner), id(i) {}
    legacy_sql_kind dialect() const noexcept override { return s.dialect(); }
    task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) override {
      return run_statements(*this, std::move(statements));  // already inside the transaction
    }
    task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override {
      co_return co_await on_shard(
          0,
          [](std::uintptr_t p, std::uint64_t i, std::string q, std::vector<sql_value> v) {
            return at(p).tx_query(i, std::move(q), std::move(v));
          },
          s.addr(), id, std::move(sql), std::move(params));
    }
    task<void> transaction(std::move_only_function<task<void>(sql_database&)>) override {
      throw storage_error("nested transactions are not supported");
    }
  };

  std::uintptr_t addr() const noexcept { return reinterpret_cast<std::uintptr_t>(s_.get()); }
  std::shared_ptr<sql_store> s_;
};

}  // namespace

database shard_view(const database& on_shard0) {
  auto store = std::dynamic_pointer_cast<sql_store>(on_shard0.sql_shared());
  if (!store) return database(on_shard0.kv_shared());  // built without SQLite: KV only
  return database(on_shard0.kv_shared(), std::make_shared<shard0_sql>(std::move(store)));
}

}  // namespace cbot::storage
