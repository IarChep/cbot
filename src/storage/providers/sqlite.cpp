module;
#include <sqlite3.h>
module cbot.storage.providers.sqlite;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql_store;

namespace cbot::storage {

namespace {

struct stmt_free {
  void operator()(sqlite3_stmt* s) const noexcept { sqlite3_finalize(s); }
};
struct db_close {
  void operator()(sqlite3* d) const noexcept { sqlite3_close_v2(d); }
};

storage_errc class_of(int rc) {
  switch (rc & 0xff) {
    case SQLITE_BUSY:
    case SQLITE_LOCKED: return storage_errc::timeout;
    case SQLITE_CONSTRAINT: return storage_errc::constraint;
    case SQLITE_ERROR:
    case SQLITE_MISMATCH:
    case SQLITE_RANGE: return storage_errc::invalid;
    default: return storage_errc::other;
  }
}

}  // namespace

namespace detail {

struct sqlite_db {
  sqlite_db(const std::filesystem::path& path, bool full_sync) {
    auto file = path.string();
    int rc = sqlite3_open_v2(file.c_str(), std::out_ptr(db_),
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc != SQLITE_OK)
      throw storage_error(storage_errc::unavailable,
                          std::format("sqlite open '{}': {}", file, db_ ? sqlite3_errmsg(db_.get()) : sqlite3_errstr(rc)));
    // first: switching to WAL takes the file's lock and must wait for another connection (a shard)
    sync_exec(std::format("PRAGMA busy_timeout={}", default_busy_timeout.count()), {});
    // without WAL every KV/FSM write is a separate fsync
    sync_exec("PRAGMA journal_mode=WAL", {});
    sync_exec(full_sync ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL", {});
  }

  bool in_transaction() const noexcept { return !sqlite3_get_autocommit(db_.get()); }

  // Statements are prepared once per connection and reused (as Python's sqlite3 and rusqlite's
  // prepare_cached do): parsing a statement costs as much as running a small one. Callers hold the
  // connection's lease, so the cache needs no lock.
  sql_result sync_exec(const std::string& sql, std::span<const sql_value> params) {
    sqlite3_stmt* st = prepared(sql);  // ownership: borrowed from cache_
    struct reset {  // a cached statement goes back clean, also after a failure
      sqlite3_stmt* s;  // ownership: borrowed from cache_
      ~reset() {
        sqlite3_reset(s);
        sqlite3_clear_bindings(s);
      }
    } on_exit{st};
    for (int i = 0; i < int(params.size()); ++i) {
      std::visit(
          [&]<class V>(const V& v) {
            if constexpr (std::same_as<V, std::monostate>) sqlite3_bind_null(st, i + 1);
            else if constexpr (std::same_as<V, std::int64_t>) sqlite3_bind_int64(st, i + 1, v);
            else if constexpr (std::same_as<V, double>) sqlite3_bind_double(st, i + 1, v);
            else sqlite3_bind_text(st, i + 1, v.data(), int(v.size()), SQLITE_TRANSIENT);
          },
          params[std::size_t(i)]);
    }
    sql_result r;
    int ncol = sqlite3_column_count(st);
    for (int c = 0; c < ncol; ++c) r.columns.emplace_back(sqlite3_column_name(st, c));
    for (;;) {
      int rc = sqlite3_step(st);
      if (rc == SQLITE_DONE) break;
      if (rc != SQLITE_ROW)
        throw storage_error(class_of(sqlite3_extended_errcode(db_.get())),
                            std::format("sqlite: {} in \"{}\"", sqlite3_errmsg(db_.get()), sql));
      auto& row = r.rows.emplace_back();
      for (int c = 0; c < ncol; ++c) {
        switch (sqlite3_column_type(st, c)) {
          case SQLITE_NULL: row.emplace_back(std::monostate{}); break;
          case SQLITE_INTEGER: row.emplace_back(std::int64_t{sqlite3_column_int64(st, c)}); break;
          case SQLITE_FLOAT: row.emplace_back(sqlite3_column_double(st, c)); break;
          default: {
            auto* p = reinterpret_cast<const char*>(sqlite3_column_text(st, c));
            row.emplace_back(std::string(p, std::size_t(sqlite3_column_bytes(st, c))));
          }
        }
      }
    }
    r.affected = sqlite3_changes64(db_.get());
    return r;
  }

 private:
  sqlite3_stmt* prepared(const std::string& sql) {
    if (auto it = cache_.find(sql); it != cache_.end()) return it->second.get();
    std::unique_ptr<sqlite3_stmt, stmt_free> st;
    const char* tail = nullptr;
    if (int rc = sqlite3_prepare_v3(db_.get(), sql.c_str(), int(sql.size()), SQLITE_PREPARE_PERSISTENT, std::out_ptr(st), &tail);
        rc != SQLITE_OK)
      throw storage_error(class_of(rc), std::format("sqlite: {} in \"{}\"", sqlite3_errmsg(db_.get()), sql));
    if (std::string_view(tail).find_first_not_of(" \t\r\n;") != std::string_view::npos)
      throw storage_error(storage_errc::invalid, std::format("sqlite: one statement per query: \"{}\"", sql));
    // ponytail: dropped wholesale when full; an LRU only if a bot cycles through >128 distinct statements
    if (cache_.size() >= max_cached) cache_.clear();
    return cache_.emplace(sql, std::move(st)).first->second.get();
  }

  static constexpr std::size_t max_cached = 128;  // Python sqlite3's default
  // declared before the cache: statements are finalized before the connection closes
  std::unique_ptr<sqlite3, db_close> db_;
  std::unordered_map<std::string, std::unique_ptr<sqlite3_stmt, stmt_free>> cache_;
};

}  // namespace detail

// ---- the provider ----

sqlite_connection::sqlite_connection(std::unique_ptr<detail::sqlite_db> db) noexcept : db_(std::move(db)) {}
sqlite_connection::sqlite_connection(sqlite_connection&&) noexcept = default;
sqlite_connection& sqlite_connection::operator=(sqlite_connection&&) noexcept = default;
sqlite_connection::~sqlite_connection() = default;

namespace {
task<sql_result> run_exec(detail::sqlite_db& db, statement_ref s, std::span<const sql_value> params) {
  std::string sql(s.text);
  co_return co_await offload([&] { return db.sync_exec(sql, params); });
}
// SQLite has nothing to reconnect: a statement stopped half-way finished on the pool thread (offload
// waits for it); only a transaction it left open must end.
task<void> run_reset(detail::sqlite_db& db) {
  co_await offload([&] {
    if (db.in_transaction()) db.sync_exec("ROLLBACK", {});
  });
}
task<sqlite_connection> open_connection(std::filesystem::path path, bool full_sync) {
  co_return sqlite_connection(co_await offload([&] { return std::make_unique<detail::sqlite_db>(path, full_sync); }));
}
}  // namespace

op<sql_result> sqlite_connection::exec(statement_ref s, std::span<const sql_value> params) {
  return run_exec(*db_, s, params);
}
op<void> sqlite_connection::reset() { return run_reset(*db_); }

op<sqlite_connection> sqlite_provider::connect() { return open_connection(path, full_sync); }

task<sqlite_provider> sqlite_provider::open(const url& u) {
  sqlite_provider p;
  p.path = u.path;
  if (p.path.empty()) throw config_error("storage URL: sqlite needs a path (sqlite:<path> or sqlite::memory:)");
  for (auto& [k, v] : u.query) {
    if (k == "pool") {
      if (u.path == ":memory:" && v != "1")
        throw config_error("storage URL: sqlite::memory: is one connection's database: pool must be 1");
    } else if (k == "sync") {
      if (v != "normal" && v != "full") throw config_error("storage URL: sqlite sync must be normal or full");
      p.full_sync = v == "full";
    } else {
      throw config_error(std::format("storage URL: unknown sqlite option '{}' (pool, sync)", k));
    }
  }
  co_return p;
}

// ---- sql_store over SQLite (until plan task 17) ----

namespace {

class sqlite_backend final : public sql_backend {
 public:
  explicit sqlite_backend(const std::filesystem::path& path) : db_(path, false) {}
  legacy_sql_kind dialect() const noexcept override { return legacy_sql_kind::sqlite; }
  task<sql_result> exec(std::string sql, std::vector<sql_value> params) override {
    co_return co_await offload([&] { return db_.sync_exec(sql, params); });
  }
  task<void> reset() override {
    co_await offload([this] {
      if (db_.in_transaction()) db_.sync_exec("ROLLBACK", {});
    });
  }

 private:
  detail::sqlite_db db_;
};

}  // namespace

task<std::shared_ptr<sql_store>> open_sqlite(std::filesystem::path path) {
  auto s = std::make_shared<sql_store>(std::make_unique<sqlite_backend>(path));
  co_await s->init();
  co_return s;
}

}  // namespace cbot::storage
