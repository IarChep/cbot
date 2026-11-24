module;
#include <libpq-fe.h>
module cbot.storage.postgres;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.storage.sql_store;

namespace cbot::storage {

namespace {

constexpr unsigned oid_bool = 16, oid_int8 = 20, oid_int2 = 21, oid_int4 = 23;
constexpr unsigned oid_float4 = 700, oid_float8 = 701, oid_numeric = 1700;

struct result_free {
  void operator()(PGresult* r) const noexcept { PQclear(r); }
};
struct conn_free {
  void operator()(PGconn* c) const noexcept { PQfinish(c); }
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

class postgres_backend final : public sql_backend {
 public:
  explicit postgres_backend(std::unique_ptr<PGconn, conn_free> c) : conn_(std::move(c)) {}
  task<sql_result> exec(std::string sql, std::vector<sql_value> params) override {
    co_return co_await offload([&] { return storage::exec(conn_.get(), sql, params); });
  }
  task<void> reset() override {
    co_await offload([this] { PQreset(conn_.get()); });
  }
  sql_dialect dialect() const noexcept override { return sql_dialect::postgres; }

 private:
  std::unique_ptr<PGconn, conn_free> conn_;
};

task<std::shared_ptr<sql_store>> open_postgres(std::string conninfo) {
  auto conn = co_await run_blocking([conninfo = std::move(conninfo)] {
    std::unique_ptr<PGconn, conn_free> c(PQconnectdb(conninfo.c_str()));  // owned from the first line
    if (PQstatus(c.get()) != CONNECTION_OK) throw storage_error("postgres connect: " + trimmed_error(PQerrorMessage(c.get())));
    // server NOTICEs go to our log at debug, not to stderr
    PQsetNoticeProcessor(c.get(), [](void*, const char* m) { log::debug("postgres: {}", trimmed_error(m)); }, nullptr);
    return c;
  });
  auto s = std::make_shared<sql_store>(std::make_unique<postgres_backend>(std::move(conn)));
  co_await s->init();
  co_return s;
}

}  // namespace cbot::storage
