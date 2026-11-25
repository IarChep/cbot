module;
#include <libpq-fe.h>
#ifndef _WIN32
#include <netdb.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#endif
module cbot.storage.providers.postgres;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.net.socket;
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
using result_ptr = std::unique_ptr<PGresult, result_free>;
using conn_ptr = std::unique_ptr<PGconn, conn_free>;

std::string trimmed_error(const char* msg) {
  std::string s = msg ? msg : "unknown error";
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
  return s;
}

// Parameters as text (NULL = nullptr), as PQsendQueryParams takes them.
struct text_params {
  std::vector<std::string> storage;
  std::vector<const char*> values;
  explicit text_params(std::span<const sql_value> params) : storage(params.size()), values(params.size(), nullptr) {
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
  }
};

// A result of PGRES_TUPLES_OK / PGRES_COMMAND_OK as sql_result.
sql_result to_result(PGresult* r) {
  sql_result out;
  int ncol = PQnfields(r);
  for (int col = 0; col < ncol; ++col) out.columns.emplace_back(PQfname(r, col));
  for (int row = 0; row < PQntuples(r); ++row) {
    auto& dst = out.rows.emplace_back();
    for (int col = 0; col < ncol; ++col) {
      if (PQgetisnull(r, row, col)) {
        dst.emplace_back(std::monostate{});
        continue;
      }
      std::string_view v(PQgetvalue(r, row, col), std::size_t(PQgetlength(r, row, col)));
      switch (PQftype(r, col)) {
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
  if (const char* n = PQcmdTuples(r); n && *n) std::from_chars(n, n + std::strlen(n), out.affected);
  return out;
}

bool ok_status(ExecStatusType s) { return s == PGRES_COMMAND_OK || s == PGRES_TUPLES_OK; }

void quiet_notices(PGconn* c) {  // server NOTICEs go to our log at debug, not to stderr
  PQsetNoticeProcessor(c, [](void*, const char* m) { log::debug("postgres: {}", trimmed_error(m)); }, nullptr);
}

// The class of a server error by its SQLSTATE.
storage_errc class_of(const PGresult* r) {
  const char* st = PQresultErrorField(r, PG_DIAG_SQLSTATE);
  std::string_view s = st ? st : "";
  if (s.starts_with("23")) return storage_errc::constraint;
  if (s == "40001" || s == "40P01") return storage_errc::conflict;
  if (s.starts_with("42") || s.starts_with("22")) return storage_errc::invalid;
  if (s == "57014") return storage_errc::timeout;
  if (s.starts_with("57P") || s.starts_with("08")) return storage_errc::unknown_outcome;  // shutdown, connection
  return storage_errc::other;
}

}  // namespace

namespace detail {

class pg_core {
 public:
  explicit pg_core(std::string conninfo) : conninfo_(std::move(conninfo)) {}
  bool connected() const noexcept { return conn_ && PQstatus(conn_.get()) == CONNECTION_OK; }

#ifdef _WIN32
  // Windows: the blocking libpq calls run on the pool (plan 4c, ruling 3: the native path is Linux's).
  task<void> connect() {
    conn_ = co_await offload([this] {
      conn_ptr c(PQconnectdb(conninfo_.c_str()));
      if (PQstatus(c.get()) != CONNECTION_OK)
        throw storage_error(storage_errc::unavailable, "postgres connect: " + trimmed_error(PQerrorMessage(c.get())));
      quiet_notices(c.get());
      return c;
    });
  }
  task<sql_result> exec(std::string_view text, std::span<const sql_value> params) {
    co_return co_await offload([&] { return blocking_exec(text, params); });
  }
  task<std::vector<sql_result>> pipeline(std::span<const statement_ref> st, std::span<const std::vector<sql_value>> params) {
    co_return co_await offload([&] {
      blocking_exec("BEGIN", {});
      std::vector<sql_result> out;
      for (std::size_t i = 0; i < st.size(); ++i) {
        try {
          out.push_back(blocking_exec(st[i].text, params[i]));
        } catch (const storage_error& e) {
          if (connected()) blocking_exec("ROLLBACK", {});
          throw storage_error(e.code(), std::format("statement {}: {}", i + 1, e.what()));
        }
      }
      blocking_exec("COMMIT", {});
      return out;
    });
  }

 private:
  sql_result blocking_exec(std::string_view text, std::span<const sql_value> params) {
    if (!connected()) throw storage_error(storage_errc::unavailable, "postgres: not connected");
    std::string sql(text);
    text_params p(params);
    result_ptr r(PQexecParams(conn_.get(), sql.c_str(), int(params.size()), nullptr, p.values.data(), nullptr, nullptr, 0));
    if (!r || PQstatus(conn_.get()) != CONNECTION_OK) {
      auto msg = trimmed_error(PQerrorMessage(conn_.get()));
      conn_.reset();
      throw storage_error(storage_errc::unknown_outcome, "postgres: " + msg);
    }
    if (!ok_status(PQresultStatus(r.get())))
      throw storage_error(class_of(r.get()), std::format("postgres: {} in \"{}\"", trimmed_error(PQresultErrorMessage(r.get())), sql));
    return to_result(r.get());
  }

 public:
#else
  // Linux: libpq in non-blocking mode driven by the event loop (probe lib/tools/probes/phase4c/pgnb.cpp).
  task<void> connect() {
    conn_.reset();
    auto params = co_await connect_params();
    std::vector<const char*> keys, values;
    for (auto& [k, v] : params) {
      keys.push_back(k.c_str());
      values.push_back(v.c_str());
    }
    keys.push_back(nullptr);
    values.push_back(nullptr);
    conn_ptr c(PQconnectStartParams(keys.data(), values.data(), 0));
    if (!c || PQstatus(c.get()) == CONNECTION_BAD)
      throw storage_error(storage_errc::unavailable,
                          "postgres connect: " + trimmed_error(c ? PQerrorMessage(c.get()) : "out of memory"));
    for (auto st = PGRES_POLLING_WRITING; st != PGRES_POLLING_OK;) {
      if (st == PGRES_POLLING_FAILED)
        throw storage_error(storage_errc::unavailable, "postgres connect: " + trimmed_error(PQerrorMessage(c.get())));
      co_await net::wait_fd(PQsocket(c.get()), st == PGRES_POLLING_READING ? net::io::read : net::io::write,
                            std::chrono::seconds(30));
      st = PQconnectPoll(c.get());
    }
    if (PQsetnonblocking(c.get(), 1) != 0)
      throw storage_error(storage_errc::unavailable, "postgres: " + trimmed_error(PQerrorMessage(c.get())));
    quiet_notices(c.get());
    conn_ = std::move(c);
  }

  task<sql_result> exec(std::string_view text, std::span<const sql_value> params) {
    check_idle();
    std::string sql(text);
    text_params p(params);
    if (!PQsendQueryParams(conn_.get(), sql.c_str(), int(params.size()), nullptr, p.values.data(), nullptr, nullptr, 0))
      fail(false, "send");
    co_await flush();
    std::optional<sql_result> out;
    std::string error;
    storage_errc code = storage_errc::other;
    for (;;) {
      auto r = co_await next_result();
      if (!r) break;
      auto st = PQresultStatus(r.get());
      if (ok_status(st)) {
        out = to_result(r.get());
      } else if (error.empty()) {
        error = trimmed_error(PQresultErrorMessage(r.get()));
        code = class_of(r.get());
      }
    }
    if (!error.empty()) {
      if (!connected()) {  // the server ended the session with the error (a shutdown)
        conn_.reset();
        code = storage_errc::unknown_outcome;
      }
      throw storage_error(code, std::format("postgres: {} in \"{}\"", error, sql));
    }
    co_return out ? std::move(*out) : sql_result{};
  }

  // Pipeline mode with one sync point: the statements form one implicit transaction (all or nothing).
  task<std::vector<sql_result>> pipeline(std::span<const statement_ref> statements,
                                         std::span<const std::vector<sql_value>> params) {
    check_idle();
    if (!PQenterPipelineMode(conn_.get())) fail(false, "pipeline");
    for (std::size_t i = 0; i < statements.size(); ++i) {
      std::string sql(statements[i].text);
      text_params p(params[i]);
      if (!PQsendQueryParams(conn_.get(), sql.c_str(), int(params[i].size()), nullptr, p.values.data(), nullptr, nullptr, 0))
        fail(false, "pipeline send");
    }
    if (!PQpipelineSync(conn_.get())) fail(false, "pipeline sync");
    co_await flush();
    std::vector<sql_result> out;
    std::string error;
    storage_errc code = storage_errc::other;
    std::size_t failed_at = 0;
    for (std::size_t i = 0;;) {
      auto r = co_await next_result();
      if (!r) {  // end of one statement's results
        ++i;
        continue;
      }
      auto st = PQresultStatus(r.get());
      if (st == PGRES_PIPELINE_SYNC) break;
      if (ok_status(st)) {
        out.push_back(to_result(r.get()));
      } else if (st != PGRES_PIPELINE_ABORTED && error.empty()) {
        error = trimmed_error(PQresultErrorMessage(r.get()));
        code = class_of(r.get());
        failed_at = i + 1;
      }
    }
    if (!PQexitPipelineMode(conn_.get())) fail(true, "pipeline exit");
    if (!error.empty()) throw storage_error(code, std::format("statement {}: postgres: {}", failed_at, error));
    co_return out;
  }

 private:
  // Before sending: a connection the server closed while it was idle (a restart) is found here, so
  // the statement fails as unavailable (never sent: safe to retry), as Go's database/sql checks a
  // pooled connection before reusing it.
  void check_idle() {
    if (!conn_) throw storage_error(storage_errc::unavailable, "postgres: not connected");
    if (!PQconsumeInput(conn_.get()) || PQstatus(conn_.get()) != CONNECTION_OK) fail(false, "idle connection");
  }

  // A failure of the connection itself: drop it and throw. `sent`: the server may have the statement.
  [[noreturn]] void fail(bool sent, std::string_view what) {
    auto msg = trimmed_error(PQerrorMessage(conn_.get()));
    conn_.reset();
    throw storage_error(sent ? storage_errc::unknown_outcome : storage_errc::unavailable,
                        std::format("postgres {}: {}", what, msg));
  }

  task<void> flush() {
    for (;;) {
      int f = PQflush(conn_.get());
      if (f == 0) co_return;
      if (f < 0) fail(true, "flush");
      co_await net::wait_fd(PQsocket(conn_.get()), net::io::read | net::io::write);
      if (!PQconsumeInput(conn_.get())) fail(true, "read");
    }
  }

  // The next result, waiting for the socket; nullptr ends one statement's results.
  task<result_ptr> next_result() {
    while (PQisBusy(conn_.get())) {
      co_await net::wait_fd(PQsocket(conn_.get()), net::io::read);
      if (!PQconsumeInput(conn_.get())) fail(true, "read");
    }
    co_return result_ptr(PQgetResult(conn_.get()));
  }

  // The conninfo's parameters, with `hostaddr` resolved here when `host` is a name: PQconnectStart
  // would resolve it itself, blocking the shard's thread.
  task<std::vector<std::pair<std::string, std::string>>> connect_params() {
    char* err = nullptr;
    std::unique_ptr<PQconninfoOption, decltype(&PQconninfoFree)> opts(PQconninfoParse(conninfo_.c_str(), &err), &PQconninfoFree);
    if (!opts) {
      std::string msg = trimmed_error(err);
      PQfreemem(err);
      throw config_error("postgres: bad connection string: " + msg);
    }
    std::vector<std::pair<std::string, std::string>> out;
    std::string host;
    bool has_addr = false;
    for (auto* o = opts.get(); o->keyword; ++o) {
      if (!o->val) continue;
      out.emplace_back(o->keyword, o->val);
      if (std::string_view(o->keyword) == "host") host = o->val;
      if (std::string_view(o->keyword) == "hostaddr") has_addr = true;
    }
    bool name = !host.empty() && !host.starts_with('/') && !host.contains(',') && !host.contains(':');
    if (name && !has_addr) {
      in6_addr probe{};
      if (inet_pton(AF_INET, host.c_str(), &probe) != 1) {
        auto addr = co_await offload([host] {
          addrinfo hints{};
          hints.ai_socktype = SOCK_STREAM;
          addrinfo* res = nullptr;
          if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
            throw storage_error(storage_errc::unavailable, std::format("postgres: cannot resolve host '{}'", host));
          std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> owned(res, &freeaddrinfo);
          char buf[INET6_ADDRSTRLEN] = {};
          const void* a = res->ai_family == AF_INET6
                              ? static_cast<const void*>(&reinterpret_cast<sockaddr_in6*>(res->ai_addr)->sin6_addr)
                              : static_cast<const void*>(&reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr);
          inet_ntop(res->ai_family, a, buf, sizeof buf);
          return std::string(buf);
        });
        out.emplace_back("hostaddr", addr);
      }
    }
    co_return out;
  }

 public:
#endif

 private:
  std::string conninfo_;
  conn_ptr conn_;
};

}  // namespace detail

namespace {

std::vector<statement_ref> refs_of(const std::vector<std::string>& texts) {
  std::vector<statement_ref> out(texts.size());
  for (std::size_t i = 0; i < texts.size(); ++i) out[i].text = texts[i];
  return out;
}

// sql_store's connection (until plan task 17): reconnects itself before a statement.
class postgres_backend final : public sql_backend {
 public:
  explicit postgres_backend(std::string conninfo) : core_(std::move(conninfo)) {}
  task<void> connect() { co_await core_.connect(); }
  task<sql_result> exec(std::string sql, std::vector<sql_value> params) override {
    if (!core_.connected()) co_await core_.connect();
    auto text = to_dollar_params(sql);
    co_return co_await core_.exec(text, params);
  }
  task<std::vector<sql_result>> pipeline(std::vector<sql_statement> statements) override {
    if (!core_.connected()) co_await core_.connect();
    std::vector<std::string> texts;
    std::vector<std::vector<sql_value>> params;
    for (auto& s : statements) {
      texts.push_back(to_dollar_params(s.sql));
      params.push_back(std::move(s.params));
    }
    auto refs = refs_of(texts);
    co_return co_await core_.pipeline(refs, params);
  }
  task<void> reset() override { co_await core_.connect(); }
  legacy_sql_kind dialect() const noexcept override { return legacy_sql_kind::postgres; }

 private:
  detail::pg_core core_;
};

// A postgres:// URL without the options libpq does not know (pool).
std::string without_pool(std::string_view conninfo) {
  if (!conninfo.starts_with("postgres://") && !conninfo.starts_with("postgresql://")) return std::string(conninfo);
  auto q = conninfo.find('?');
  if (q == conninfo.npos) return std::string(conninfo);
  std::string out(conninfo.substr(0, q)), query;
  for (auto part : std::views::split(conninfo.substr(q + 1), '&')) {
    std::string_view item(part.begin(), part.end());
    if (item.empty() || item.starts_with("pool=")) continue;
    query += (query.empty() ? "" : "&") + std::string(item);
  }
  return query.empty() ? out : out + "?" + query;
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

// ---- the provider ----

postgres_connection::postgres_connection(std::unique_ptr<detail::pg_core> c) noexcept : c_(std::move(c)) {}
postgres_connection::postgres_connection(postgres_connection&&) noexcept = default;
postgres_connection& postgres_connection::operator=(postgres_connection&&) noexcept = default;
postgres_connection::~postgres_connection() = default;

op<sql_result> postgres_connection::exec(statement_ref s, std::span<const sql_value> params) {
  return c_->exec(s.text, params);
}
op<std::vector<sql_result>> postgres_connection::pipeline(std::span<const statement_ref> statements,
                                                          std::span<const std::vector<sql_value>> params) {
  return c_->pipeline(statements, params);
}
op<void> postgres_connection::reset() { return c_->connect(); }

namespace {
task<postgres_connection> connect_new(std::string conninfo) {
  auto c = std::make_unique<detail::pg_core>(std::move(conninfo));
  co_await c->connect();
  co_return postgres_connection(std::move(c));
}
}  // namespace

op<postgres_connection> postgres_provider::connect() { return connect_new(conninfo); }

task<postgres_provider> postgres_provider::open(const url& u) {
  if (u.scheme != "postgres" && u.scheme != "postgresql") throw config_error("storage URL: expected postgres://");
  postgres_provider p;
  p.conninfo = without_pool(u.text);
  co_return p;
}

task<std::shared_ptr<sql_store>> open_postgres(std::string conninfo, std::size_t pool) {
  auto info = without_pool(conninfo);
  std::vector<std::unique_ptr<sql_backend>> conns;
  for (std::size_t i = 0; i < std::max<std::size_t>(pool, 1); ++i) {
    auto c = std::make_unique<postgres_backend>(info);
    co_await c->connect();
    conns.push_back(std::move(c));
  }
  auto s = std::make_shared<sql_store>(std::move(conns));
  co_await s->init();
  co_return s;
}

}  // namespace cbot::storage
