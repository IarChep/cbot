module cbot.storage.sql_store;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;

namespace cbot::storage {

namespace {

// expires_at is unix time in milliseconds: whole seconds could expire a 1 s key after a few ms
std::int64_t unix_now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

constexpr std::string_view live = "(expires_at IS NULL OR expires_at > ?)";

}  // namespace

// Statements inside transaction(): the transaction already holds the lease.
struct sql_store::tx_view final : sql_database, kv_store {
  sql_store& s;
  explicit tx_view(sql_store& st) : s(st) {}

  task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override {
    return s.run(std::move(sql), std::move(params));
  }
  task<void> transaction(std::move_only_function<task<void>(sql_database&)>) override {
    throw storage_error("nested transactions are not supported");
  }
  task<std::optional<std::string>> get(std::string key, kv_opts = {}) override { return s.kv_get(std::move(key)); }
  task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts = {}) override {
    return s.kv_set(std::move(key), std::move(json), ttl);
  }
  task<bool> remove(std::string key, kv_opts = {}) override { return s.kv_remove(std::move(key)); }
  task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts = {}) override {
    return s.kv_scan(std::move(prefix));
  }
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts = {}) override {
    return s.kv_incr(std::move(key), by);
  }
};

sql_store::sql_store(std::unique_ptr<sql_backend> b) : backend_(std::move(b)) {}
sql_store::~sql_store() { tasks_.request_stop(); }  // the member then destroys the purge task

sql_store::lease::~lease() {
  if (s_) s_->conn_.unlock();
}

task<sql_store::lease> sql_store::acquire() {
  if (!co_await conn_.lock_for(busy_timeout))
    throw storage_error(std::format(
        "database busy for {}: a transaction is still open; inside db.tx use the `tx` argument, not c.db()",
        busy_timeout));
  co_return lease(*this);
}

task<sql_result> sql_store::run(std::string sql, std::vector<sql_value> params) {
  co_return co_await run_blocking([&] { return backend_->exec(sql, params); });
}

task<void> sql_store::init() {
  {
    auto l = co_await acquire();
    if (backend_->is_postgres()) {
      co_await run("CREATE TABLE IF NOT EXISTS cbot_kv(key TEXT PRIMARY KEY, value TEXT NOT NULL, expires_at BIGINT)", {});
      co_await run("ALTER TABLE cbot_kv ADD COLUMN IF NOT EXISTS expires_at BIGINT", {});
    } else {
      // phase-2 databases keep KV in table `kv`
      auto t = co_await run("SELECT name FROM sqlite_master WHERE type = 'table' AND name IN ('kv', 'cbot_kv')", {});
      auto has = [&](std::string_view name) {
        return std::ranges::any_of(t.rows, [&](auto& row) { return std::get<std::string>(row[0]) == name; });
      };
      bool old_kv = has("kv"), new_kv = has("cbot_kv");
      if (old_kv && !new_kv) co_await run("ALTER TABLE kv RENAME TO cbot_kv", {});
      co_await run("CREATE TABLE IF NOT EXISTS cbot_kv(key TEXT PRIMARY KEY, value TEXT NOT NULL, expires_at BIGINT)", {});
      auto col = co_await run("SELECT 1 FROM pragma_table_info('cbot_kv') WHERE name = 'expires_at'", {});
      if (col.rows.empty()) co_await run("ALTER TABLE cbot_kv ADD COLUMN expires_at BIGINT", {});
    }
  }
  if (shard_id() == 0) tasks_.spawn(purge_loop());  // several shards open one file: one purge is enough
}

task<void> sql_store::purge_loop() {
  for (;;) {
    co_await sleep(std::chrono::seconds(60));
    try {
      co_await purge_expired();
    } catch (...) {
      log::exception(std::current_exception());
    }
  }
}

task<void> sql_store::purge_expired() {
  auto l = co_await acquire();
  co_await run("DELETE FROM cbot_kv WHERE expires_at <= ?", {unix_now()});
}

task<sql_result> sql_store::query(std::string sql, std::vector<sql_value> params) {
  auto l = co_await acquire();
  co_return co_await run(std::move(sql), std::move(params));
}

// A transaction whose frame is destroyed (its body was stopped) must not hand the connection back
// inside an open BEGIN: the lease goes to a ROLLBACK task in the store's own scope instead, and the
// connection stays leased until the rollback ran.
struct sql_store::tx_guard {
  sql_store& s;
  lease& l;
  bool armed = true;
  ~tx_guard() {
    if (armed) s.tasks_.spawn(detail::unstoppable(rollback(s, std::move(l))));
  }
  // `held` keeps the connection leased until the ROLLBACK ran
  static task<void> rollback(sql_store& s, [[maybe_unused]] lease held) { co_await s.run("ROLLBACK", {}); }
};

task<void> sql_store::transaction(std::move_only_function<task<void>(sql_database&)> body) {
  auto l = co_await acquire();
  auto started = cbot::now();
  co_await run("BEGIN", {});
  tx_guard guard{*this, l};
  tx_view tx(*this);
  std::exception_ptr failure;
  try {
    co_await body(tx);
  } catch (...) {
    failure = std::current_exception();
  }
  guard.armed = false;  // from here on nothing suspends before the unstoppable COMMIT/ROLLBACK starts
  co_await detail::unstoppable(run(failure ? "ROLLBACK" : "COMMIT", {}));
  auto held = std::chrono::duration_cast<std::chrono::milliseconds>(cbot::now() - started);
  if (held > slow_tx_warning)
    log::warn("a transaction held the database for {}; every other query waited (no network calls inside db.tx)", held);
  if (failure) std::rethrow_exception(failure);
}

task<void> sql_store::begin_tx(std::uint64_t id) {
  std::optional<lease> l;
  try {
    l.emplace(co_await acquire());
    co_await run("BEGIN", {});
  } catch (...) {
    ended_early_.erase(id);  // an end_tx that came first has nothing left to end
    throw;
  }
  if (ended_early_.erase(id)) {  // its caller gave up while BEGIN waited
    co_await detail::unstoppable(run("ROLLBACK", {}));
    co_return;
  }
  open_tx_.emplace(id, std::move(*l));
}

task<sql_result> sql_store::tx_query(std::uint64_t id, std::string sql, std::vector<sql_value> params) {
  if (!open_tx_.contains(id)) throw storage_error("the transaction is not open (it failed or was rolled back)");
  co_return co_await run(std::move(sql), std::move(params));
}

task<void> sql_store::end_tx_body(std::uint64_t id, bool commit) {
  auto it = open_tx_.find(id);
  if (it == open_tx_.end()) {
    ended_early_.insert(id);
    co_return;
  }
  auto l = std::move(it->second);  // released when this returns
  open_tx_.erase(it);
  std::exception_ptr failure;
  if (commit) {
    try {
      co_await run("COMMIT", {});
      co_return;
    } catch (...) {
      failure = std::current_exception();
    }
  }
  co_await run("ROLLBACK", {});
  if (failure) std::rethrow_exception(failure);
}

task<std::optional<std::string>> sql_store::get(std::string key, kv_opts) {
  auto l = co_await acquire();
  co_return co_await kv_get(std::move(key));
}
task<void> sql_store::set(std::string key, std::string json, std::chrono::seconds ttl, kv_opts) {
  auto l = co_await acquire();
  co_await kv_set(std::move(key), std::move(json), ttl);
}
task<bool> sql_store::remove(std::string key, kv_opts) {
  auto l = co_await acquire();
  co_return co_await kv_remove(std::move(key));
}
task<std::vector<std::pair<std::string, std::string>>> sql_store::scan(std::string prefix, kv_opts) {
  auto l = co_await acquire();
  co_return co_await kv_scan(std::move(prefix));
}
task<std::int64_t> sql_store::incr(std::string key, std::int64_t by, kv_opts) {
  auto l = co_await acquire();
  co_return co_await kv_incr(std::move(key), by);
}

task<std::optional<std::string>> sql_store::kv_get(std::string key) {
  auto r = co_await run(std::format("SELECT value FROM cbot_kv WHERE key = ? AND {}", live), {std::move(key), unix_now()});
  if (r.rows.empty()) co_return std::nullopt;
  co_return std::get<std::string>(r.rows[0][0]);
}

task<void> sql_store::kv_set(std::string key, std::string json, std::chrono::seconds ttl) {
  sql_value expires = ttl.count() > 0 ? sql_value(unix_now() + std::int64_t(ttl.count()) * 1000) : sql_value();
  co_await run(
      "INSERT INTO cbot_kv(key, value, expires_at) VALUES(?, ?, ?) "
      "ON CONFLICT(key) DO UPDATE SET value = excluded.value, expires_at = excluded.expires_at",
      {std::move(key), std::move(json), std::move(expires)});
}

task<bool> sql_store::kv_remove(std::string key) {
  auto r = co_await run(std::format("DELETE FROM cbot_kv WHERE key = ? AND {}", live), {std::move(key), unix_now()});
  co_return r.affected > 0;
}

task<std::vector<std::pair<std::string, std::string>>> sql_store::kv_scan(std::string prefix) {
  sql_result r;
  if (backend_->is_postgres()) {
    r = co_await run(std::format("SELECT key, value FROM cbot_kv WHERE starts_with(key, ?) AND {} ORDER BY key COLLATE \"C\"", live),
                     {std::move(prefix), unix_now()});
  } else {
    auto len = std::int64_t(prefix.size());
    r = co_await run(std::format("SELECT key, value FROM cbot_kv WHERE substr(key, 1, ?) = ? AND {} ORDER BY key", live),
                     {len, std::move(prefix), unix_now()});
  }
  std::vector<std::pair<std::string, std::string>> out;
  for (auto& row : r.rows) out.emplace_back(std::get<std::string>(row[0]), std::get<std::string>(row[1]));
  co_return out;
}

task<std::int64_t> sql_store::kv_incr(std::string key, std::int64_t by) {
  // One statement: an expired value counts as 0 and loses its expiry; a non-integer value matches no
  // row (SQLite casts 'abc' to 0 silently, so the WHERE clause rejects it explicitly).
  std::string_view num = backend_->is_postgres() ? "BIGINT" : "INTEGER";
  auto now = unix_now();
  auto sql = std::format(
      "INSERT INTO cbot_kv(key, value, expires_at) VALUES(?, ?, NULL) ON CONFLICT(key) DO UPDATE SET "
      "value = CAST(CASE WHEN cbot_kv.expires_at <= ? THEN 0 ELSE CAST(cbot_kv.value AS {0}) END + ? AS TEXT), "
      "expires_at = CASE WHEN cbot_kv.expires_at <= ? THEN NULL ELSE cbot_kv.expires_at END "
      "WHERE cbot_kv.expires_at <= ? OR CAST(CAST(cbot_kv.value AS {0}) AS TEXT) = cbot_kv.value RETURNING value",
      num);
  std::vector<sql_value> params{key, std::to_string(by), now, by, now, now};
  auto r = co_await run(std::move(sql), std::move(params));
  if (r.rows.empty()) throw storage_error(std::format("kv '{}': incr on a value that is not an integer", key));
  auto& text = std::get<std::string>(r.rows[0][0]);
  std::int64_t n = 0;
  std::from_chars(text.data(), text.data() + text.size(), n);
  co_return n;
}

}  // namespace cbot::storage
