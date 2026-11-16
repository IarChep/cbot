module;
#include <sqlite3.h>
module cbot.storage.sqlite;
import std;
import cbot.error;
import cbot.net;
import cbot.storage;

namespace cbot::storage {

std::shared_ptr<sqlite_db> open_sqlite(const std::filesystem::path& path) { return std::make_shared<sqlite_db>(path); }

struct stmt_free {
  void operator()(sqlite3_stmt* s) const noexcept { sqlite3_finalize(s); }
};

struct unlock_on_exit {
  net::async_mutex& m;
  ~unlock_on_exit() { m.unlock(); }
};

sqlite_db::sqlite_db(const std::filesystem::path& path) {
  auto file = path.string();
  int rc = sqlite3_open_v2(file.c_str(), std::out_ptr(db_),
                           SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
  if (rc != SQLITE_OK)
    throw storage_error(std::format("sqlite open '{}': {}", file, db_ ? sqlite3_errmsg(db_.get()) : sqlite3_errstr(rc)));
  exec("CREATE TABLE IF NOT EXISTS kv(key TEXT PRIMARY KEY, value TEXT NOT NULL)", {});
}

sql_result sqlite_db::exec(const std::string& sql, const std::vector<sql_value>& params) {
  std::unique_ptr<sqlite3_stmt, stmt_free> st;
  const char* tail = nullptr;
  if (sqlite3_prepare_v2(db_.get(), sql.c_str(), int(sql.size()), std::out_ptr(st), &tail) != SQLITE_OK)
    throw storage_error(std::format("sqlite: {} in \"{}\"", sqlite3_errmsg(db_.get()), sql));
  if (std::string_view(tail).find_first_not_of(" \t\r\n;") != std::string_view::npos)
    throw storage_error(std::format("sqlite: one statement per query: \"{}\"", sql));
  for (int i = 0; i < int(params.size()); ++i) {
    std::visit(
        [&]<class V>(const V& v) {
          if constexpr (std::same_as<V, std::monostate>) sqlite3_bind_null(st.get(), i + 1);
          else if constexpr (std::same_as<V, std::int64_t>) sqlite3_bind_int64(st.get(), i + 1, v);
          else if constexpr (std::same_as<V, double>) sqlite3_bind_double(st.get(), i + 1, v);
          else sqlite3_bind_text(st.get(), i + 1, v.data(), int(v.size()), SQLITE_TRANSIENT);
        },
        params[std::size_t(i)]);
  }
  sql_result r;
  int ncol = sqlite3_column_count(st.get());
  for (int c = 0; c < ncol; ++c) r.columns.emplace_back(sqlite3_column_name(st.get(), c));
  for (;;) {
    int rc = sqlite3_step(st.get());
    if (rc == SQLITE_DONE) break;
    if (rc != SQLITE_ROW) throw storage_error(std::format("sqlite: {} in \"{}\"", sqlite3_errmsg(db_.get()), sql));
    auto& row = r.rows.emplace_back();
    for (int c = 0; c < ncol; ++c) {
      switch (sqlite3_column_type(st.get(), c)) {
        case SQLITE_NULL: row.emplace_back(std::monostate{}); break;
        case SQLITE_INTEGER: row.emplace_back(std::int64_t{sqlite3_column_int64(st.get(), c)}); break;
        case SQLITE_FLOAT: row.emplace_back(sqlite3_column_double(st.get(), c)); break;
        default: {
          auto* p = reinterpret_cast<const char*>(sqlite3_column_text(st.get(), c));
          row.emplace_back(std::string(p, std::size_t(sqlite3_column_bytes(st.get(), c))));
        }
      }
    }
  }
  r.affected = sqlite3_changes64(db_.get());
  return r;
}

net::task<sql_result> sqlite_db::run(std::string sql, std::vector<sql_value> params) {
  co_return co_await net::run_blocking([&] { return exec(sql, params); });
}

net::task<sql_result> sqlite_db::locked(std::string sql, std::vector<sql_value> params) {
  co_await mtx_.lock();
  unlock_on_exit guard{mtx_};
  co_return co_await run(std::move(sql), std::move(params));
}

net::task<sql_result> sqlite_db::query(std::string sql, std::vector<sql_value> params) {
  return locked(std::move(sql), std::move(params));
}

net::task<void> sqlite_db::transaction(std::move_only_function<net::task<void>(sql_database&)> body) {
  co_await mtx_.lock();
  unlock_on_exit guard{mtx_};
  co_await run("BEGIN", {});
  tx_view tx(*this);
  std::exception_ptr failure;
  try {
    co_await body(tx);
  } catch (...) {
    failure = std::current_exception();
  }
  if (failure) {
    co_await run("ROLLBACK", {});
    std::rethrow_exception(failure);
  }
  co_await run("COMMIT", {});
}

net::task<std::optional<std::string>> sqlite_db::get(std::string key) {
  auto r = co_await locked("SELECT value FROM kv WHERE key = ?", {std::move(key)});
  if (r.rows.empty()) co_return std::nullopt;
  co_return std::get<std::string>(r.rows[0][0]);
}

net::task<void> sqlite_db::set(std::string key, std::string json) {
  co_await locked("INSERT INTO kv(key, value) VALUES(?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value",
                  {std::move(key), std::move(json)});
}

net::task<bool> sqlite_db::remove(std::string key) {
  auto r = co_await locked("DELETE FROM kv WHERE key = ?", {std::move(key)});
  co_return r.affected > 0;
}

net::task<std::vector<std::pair<std::string, std::string>>> sqlite_db::scan(std::string prefix) {
  auto len = std::int64_t(prefix.size());
  auto r = co_await locked("SELECT key, value FROM kv WHERE substr(key, 1, ?) = ? ORDER BY key", {len, std::move(prefix)});
  std::vector<std::pair<std::string, std::string>> out;
  for (auto& row : r.rows) out.emplace_back(std::get<std::string>(row[0]), std::get<std::string>(row[1]));
  co_return out;
}

}  // namespace cbot::storage
