module;
#include <libpq-fe.h>
module cbot.storage.postgres;
import std;
import cbot.error;
import cbot.log;
import cbot.net;
import cbot.storage;

namespace cbot::storage {

struct postgres::impl {
  PGconn* conn = nullptr;
  ~impl() {
    if (conn) PQfinish(conn);
  }
};

namespace {

constexpr unsigned oid_bool = 16, oid_int8 = 20, oid_int2 = 21, oid_int4 = 23;
constexpr unsigned oid_float4 = 700, oid_float8 = 701, oid_numeric = 1700;

struct result_free {
  void operator()(PGresult* r) const noexcept { PQclear(r); }
};

std::string trimmed_error(const char* msg) {
  std::string s = msg ? msg : "unknown error";
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
  return s;
}

sql_result exec(PGconn* c, const std::string& sql, const std::vector<sql_value>& params) {
  if (PQstatus(c) != CONNECTION_OK) PQreset(c);  // server restarted / network blip
  if (PQstatus(c) != CONNECTION_OK) throw storage_error("postgres: " + trimmed_error(PQerrorMessage(c)));

  auto text = to_dollar_params(sql);
  std::vector<std::string> storage(params.size());
  std::vector<const char*> values(params.size(), nullptr);
  for (std::size_t i = 0; i < params.size(); ++i) {
    std::visit(
        [&]<class V>(const V& v) {
          if constexpr (std::same_as<V, std::monostate>) return;  // NULL
          else if constexpr (std::same_as<V, std::string>) storage[i] = v;
          else storage[i] = std::format("{}", v);
          values[i] = storage[i].c_str();
        },
        params[i]);
  }
  std::unique_ptr<PGresult, result_free> r(
      PQexecParams(c, text.c_str(), int(params.size()), nullptr, values.data(), nullptr, nullptr, 0));
  auto status = PQresultStatus(r.get());
  if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK)
    throw storage_error(std::format("postgres: {} in \"{}\"", trimmed_error(PQresultErrorMessage(r.get())), sql));

  sql_result out;
  int ncol = PQnfields(r.get());
  for (int col = 0; col < ncol; ++col) out.columns.emplace_back(PQfname(r.get(), col));
  for (int row = 0; row < PQntuples(r.get()); ++row) {
    auto& dst = out.rows.emplace_back();
    for (int col = 0; col < ncol; ++col) {
      if (PQgetisnull(r.get(), row, col)) {
        dst.emplace_back(std::monostate{});
        continue;
      }
      std::string_view v(PQgetvalue(r.get(), row, col), std::size_t(PQgetlength(r.get(), row, col)));
      switch (PQftype(r.get(), col)) {
        case oid_int2:
        case oid_int4:
        case oid_int8: {
          std::int64_t n = 0;
          std::from_chars(v.data(), v.data() + v.size(), n);
          dst.emplace_back(n);
          break;
        }
        case oid_bool: dst.emplace_back(std::int64_t{v == "t"}); break;
        case oid_float4:
        case oid_float8:
        case oid_numeric: {
          double d = 0;
          std::from_chars(v.data(), v.data() + v.size(), d);
          dst.emplace_back(d);
          break;
        }
        default: dst.emplace_back(std::string(v));
      }
    }
  }
  if (const char* n = PQcmdTuples(r.get()); n && *n) std::from_chars(n, n + std::strlen(n), out.affected);
  return out;
}

struct unlock_on_exit {
  net::async_mutex& m;
  ~unlock_on_exit() { m.unlock(); }
};

}  // namespace

std::string to_dollar_params(std::string_view sql) {
  std::string out;
  int n = 0;
  char quote = 0;
  for (char ch : sql) {
    if (quote) {
      if (ch == quote) quote = 0;  // '' / "" escapes simply toggle twice
      out += ch;
    } else if (ch == '\'' || ch == '"') {
      quote = ch;
      out += ch;
    } else if (ch == '?') {
      out += std::format("${}", ++n);
    } else {
      out += ch;
    }
  }
  return out;
}

struct postgres::tx_view final : sql_database {
  postgres& db;
  explicit tx_view(postgres& d) : db(d) {}
  net::task<sql_result> query(std::string sql, std::vector<sql_value> params = {}) override {
    return db.run(std::move(sql), std::move(params));
  }
  net::task<void> transaction(std::move_only_function<net::task<void>(sql_database&)>) override {
    throw storage_error("postgres: nested transactions are not supported");
  }
};

postgres::postgres(std::unique_ptr<impl> p) : p_(std::move(p)) {}
postgres::~postgres() = default;

net::task<std::shared_ptr<postgres>> open_postgres(std::string conninfo) {
  auto p = co_await net::run_blocking([conninfo = std::move(conninfo)] {
    auto i = std::make_unique<postgres::impl>();
    i->conn = PQconnectdb(conninfo.c_str());
    if (PQstatus(i->conn) != CONNECTION_OK)
      throw storage_error("postgres connect: " + trimmed_error(PQerrorMessage(i->conn)));
    // server NOTICEs go to our log at debug, not to stderr
    PQsetNoticeProcessor(i->conn, [](void*, const char* m) { log::debug("postgres: {}", trimmed_error(m)); }, nullptr);
    exec(i->conn, "CREATE TABLE IF NOT EXISTS cbot_kv(key TEXT PRIMARY KEY, value TEXT NOT NULL)", {});
    return i;
  });
  co_return std::make_shared<postgres>(std::move(p));
}

net::task<sql_result> postgres::run(std::string sql, std::vector<sql_value> params) {
  co_return co_await net::run_blocking([&] { return exec(p_->conn, sql, params); });
}

net::task<sql_result> postgres::locked(std::string sql, std::vector<sql_value> params) {
  co_await mtx_.lock();
  unlock_on_exit guard{mtx_};
  co_return co_await run(std::move(sql), std::move(params));
}

net::task<sql_result> postgres::query(std::string sql, std::vector<sql_value> params) {
  return locked(std::move(sql), std::move(params));
}

net::task<void> postgres::transaction(std::move_only_function<net::task<void>(sql_database&)> body) {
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

net::task<std::optional<std::string>> postgres::get(std::string key) {
  auto r = co_await locked("SELECT value FROM cbot_kv WHERE key = ?", {std::move(key)});
  if (r.rows.empty()) co_return std::nullopt;
  co_return std::get<std::string>(r.rows[0][0]);
}

net::task<void> postgres::set(std::string key, std::string json) {
  co_await locked(
      "INSERT INTO cbot_kv(key, value) VALUES(?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value",
      {std::move(key), std::move(json)});
}

net::task<bool> postgres::remove(std::string key) {
  auto r = co_await locked("DELETE FROM cbot_kv WHERE key = ?", {std::move(key)});
  co_return r.affected > 0;
}

net::task<std::vector<std::pair<std::string, std::string>>> postgres::scan(std::string prefix) {
  auto r = co_await locked("SELECT key, value FROM cbot_kv WHERE starts_with(key, ?) ORDER BY key COLLATE \"C\"",
                           {std::move(prefix)});
  std::vector<std::pair<std::string, std::string>> out;
  for (auto& row : r.rows) out.emplace_back(std::get<std::string>(row[0]), std::get<std::string>(row[1]));
  co_return out;
}

}  // namespace cbot::storage
