module;
#include <sqlite3.h>
module cbot.storage.sqlite;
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

class sqlite_backend final : public sql_backend {
 public:
  explicit sqlite_backend(const std::filesystem::path& path) {
    auto file = path.string();
    int rc = sqlite3_open_v2(file.c_str(), std::out_ptr(db_),
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (rc != SQLITE_OK)
      throw storage_error(std::format("sqlite open '{}': {}", file, db_ ? sqlite3_errmsg(db_.get()) : sqlite3_errstr(rc)));
    // first: switching to WAL takes the file's lock and must wait for another connection (a shard)
    exec(std::format("PRAGMA busy_timeout={}", default_busy_timeout.count()), {});
    // without WAL every KV/FSM write is a separate fsync
    exec("PRAGMA journal_mode=WAL", {});
    exec("PRAGMA synchronous=NORMAL", {});
  }

  bool is_postgres() const noexcept override { return false; }

  sql_result exec(const std::string& sql, const std::vector<sql_value>& params) override {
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

 private:
  std::unique_ptr<sqlite3, db_close> db_;
};

}  // namespace

task<std::shared_ptr<sql_store>> open_sqlite(std::filesystem::path path) {
  auto s = std::make_shared<sql_store>(std::make_unique<sqlite_backend>(path));
  co_await s->init();
  co_return s;
}

}  // namespace cbot::storage
