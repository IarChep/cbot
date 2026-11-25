module;
#include <mysql.h>
#include <errmsg.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#endif
module cbot.storage.providers.mysql;
import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.storage;

namespace cbot::storage {

namespace {

storage_errc class_of(unsigned e) {
  switch (e) {
    case 1062: case 1586: case 1451: case 1452: case 1048: case 1364: case 3819: return storage_errc::constraint;
    case 1213: return storage_errc::conflict;
    case 1205: case 3024: return storage_errc::timeout;
    case 1064: case 1146: case 1054: case 1149: case 1366: case 1292: case 1406: case 1050: case 1210:
      return storage_errc::invalid;
    case 1053: case 1927: return storage_errc::unknown_outcome;  // shutdown, connection killed
    default: return storage_errc::other;
  }
}
struct mysql_closer {
  void operator()(MYSQL* m) const noexcept { mysql_close(m); }
};

bool client_error(unsigned e) { return e >= 2000 && e < 3000; }  // CR_*: the connection itself

bool numeric_ip(const std::string& host) {
  in6_addr a{};
  return inet_pton(AF_INET, host.c_str(), &a) == 1 || inet_pton(AF_INET6, host.c_str(), &a) == 1;
}

std::string ip_of(const net::endpoint& ep) {
  char buf[INET6_ADDRSTRLEN] = {};
  auto* sa = reinterpret_cast<const sockaddr*>(ep.addr.data());
  const void* a = sa->sa_family == AF_INET6 ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr)
                                             : static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(sa)->sin_addr);
  inet_ntop(sa->sa_family, a, buf, sizeof buf);
  return buf;
}

}  // namespace

namespace detail {

class mysql_core {
 public:
  explicit mysql_core(mysql_settings o) : o_(std::move(o)) {}
  mysql_core(const mysql_core&) = delete;
  mysql_core& operator=(const mysql_core&) = delete;
  ~mysql_core() { close(); }

  task<void> connect() {
    close();
    auto host = o_.host;
    // TLS: the name goes to Connector/C as given (its certificate check needs it; that path blocks on
    // the offload pool anyway). Without TLS a name is resolved by us: Connector/C would block the shard.
    if (!o_.ssl && !numeric_ip(host)) {
      auto eps = co_await net::resolve(host, o_.port);
      if (eps.empty()) throw storage_error(storage_errc::unavailable, std::format("mysql: cannot resolve host '{}'", host));
      host = ip_of(eps.front());
    }
    m_.reset(mysql_init(nullptr));
    if (!m_) throw storage_error(storage_errc::unavailable, "mysql: out of memory");
    mysql_options(m_.get(), MYSQL_SET_CHARSET_NAME, "utf8mb4");
    if (o_.ssl) {
      my_bool on = 1;
      bool ok = mysql_options(m_.get(), MYSQL_OPT_SSL_ENFORCE, &on) == 0 &&
                mysql_options(m_.get(), MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &on) == 0 &&
                (o_.ssl_ca.empty() || mysql_options(m_.get(), MYSQL_OPT_SSL_CA, o_.ssl_ca.c_str()) == 0);
      if (!ok) {  // fail closed: never a connection without the checks asked for
        close();
        throw storage_error(storage_errc::unavailable, "mysql: cannot enable TLS verification");
      }
    } else {
      mysql_options(m_.get(), MYSQL_OPT_NONBLOCK, nullptr);
    }
    MYSQL* ret = nullptr;  // ownership: borrowed (Connector/C hands back m_ itself)
    const char* db = o_.database.empty() ? nullptr : o_.database.c_str();
    if (o_.ssl) {
      ret = co_await offload([&] {
        return mysql_real_connect(m_.get(), host.c_str(), o_.user.c_str(), o_.password.c_str(), db, o_.port, nullptr, 0);
      });
    } else {
      int st = mysql_real_connect_start(&ret, m_.get(), host.c_str(), o_.user.c_str(), o_.password.c_str(), db, o_.port, nullptr, 0);
      while (st) st = mysql_real_connect_cont(&ret, m_.get(), co_await wait(st));
    }
    if (!ret) {
      std::string msg = mysql_error(m_.get());
      close();
      throw storage_error(storage_errc::unavailable, "mysql connect: " + msg);
    }
  }

  task<sql_result> exec(std::string_view text, std::span<const sql_value> params) {
    check_idle();
    std::string sql(text);
    MYSQL_STMT* s = co_await prepared(sql);
    // parameters
    std::vector<MYSQL_BIND> in(params.size());
    std::vector<std::int64_t> ints(params.size());
    std::vector<double> reals(params.size());
    std::vector<unsigned long> lens(params.size());
    for (std::size_t i = 0; i < params.size(); ++i) {
      auto& b = in[i];
      std::visit(
          [&]<class V>(const V& v) {
            if constexpr (std::same_as<V, std::monostate>) {
              b.buffer_type = MYSQL_TYPE_NULL;
            } else if constexpr (std::same_as<V, std::int64_t>) {
              ints[i] = v;
              b.buffer_type = MYSQL_TYPE_LONGLONG;
              b.buffer = &ints[i];
            } else if constexpr (std::same_as<V, double>) {
              reals[i] = v;
              b.buffer_type = MYSQL_TYPE_DOUBLE;
              b.buffer = &reals[i];
            } else {
              lens[i] = v.size();
              b.buffer_type = MYSQL_TYPE_STRING;
              b.buffer = const_cast<char*>(v.data());
              b.buffer_length = v.size();
              b.length = &lens[i];
            }
          },
          params[i]);
    }
    if (mysql_stmt_param_count(s) != params.size())
      throw storage_error(storage_errc::invalid, std::format("mysql: {} parameters given, the statement has {}: \"{}\"",
                                                             params.size(), mysql_stmt_param_count(s), sql));
    if (!params.empty() && mysql_stmt_bind_param(s, in.data())) stmt_failed(s, true, sql);
    if (co_await step(s, &mysql_stmt_execute_start, &mysql_stmt_execute_cont, &mysql_stmt_execute)) stmt_failed(s, true, sql);
    sql_result r;
    unsigned ncol = mysql_stmt_field_count(s);
    if (ncol == 0) {
      r.affected = std::int64_t(mysql_stmt_affected_rows(s));
      co_return r;
    }
    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> meta(mysql_stmt_result_metadata(s), &mysql_free_result);
    if (!meta) stmt_failed(s, true, sql);
    MYSQL_FIELD* fields = mysql_fetch_fields(meta.get());
    for (unsigned c = 0; c < ncol; ++c) r.columns.emplace_back(fields[c].name);
    if (co_await step(s, &mysql_stmt_store_result_start, &mysql_stmt_store_result_cont, &mysql_stmt_store_result))
      stmt_failed(s, true, sql);
    struct free_result {
      MYSQL_STMT* s;
      ~free_result() { mysql_stmt_free_result(s); }
    } on_exit{s};
    // every column as text, converted by its type below; rows are buffered: fetch does not touch the socket
    std::vector<MYSQL_BIND> out(ncol);
    std::vector<std::string> bufs(ncol, std::string(64, '\0'));
    std::vector<unsigned long> olens(ncol);
    std::vector<my_bool> nulls(ncol), errs(ncol);
    for (unsigned c = 0; c < ncol; ++c) {
      out[c].buffer_type = MYSQL_TYPE_STRING;
      out[c].buffer = bufs[c].data();
      out[c].buffer_length = bufs[c].size();
      out[c].length = &olens[c];
      out[c].is_null = &nulls[c];
      out[c].error = &errs[c];
    }
    if (mysql_stmt_bind_result(s, out.data())) stmt_failed(s, true, sql);
    for (;;) {
      int f = mysql_stmt_fetch(s);
      if (f == MYSQL_NO_DATA) break;
      if (f == 1) stmt_failed(s, true, sql);
      auto& row = r.rows.emplace_back();
      for (unsigned c = 0; c < ncol; ++c) {
        if (nulls[c]) {
          row.emplace_back(std::monostate{});
          continue;
        }
        std::string v;
        if (olens[c] > bufs[c].size()) {  // truncated: fetch the whole column
          v.resize(olens[c]);
          MYSQL_BIND b{};
          b.buffer_type = MYSQL_TYPE_STRING;
          b.buffer = v.data();
          b.buffer_length = v.size();
          unsigned long got = 0;
          b.length = &got;
          if (mysql_stmt_fetch_column(s, &b, c, 0)) stmt_failed(s, true, sql);
        } else {
          v.assign(bufs[c].data(), olens[c]);
        }
        switch (fields[c].type) {
          case MYSQL_TYPE_TINY: case MYSQL_TYPE_SHORT: case MYSQL_TYPE_LONG: case MYSQL_TYPE_INT24:
          case MYSQL_TYPE_LONGLONG: case MYSQL_TYPE_YEAR: {
            std::int64_t n = 0;
            if (fields[c].flags & UNSIGNED_FLAG) {
              std::uint64_t u = 0;
              std::from_chars(v.data(), v.data() + v.size(), u);
              n = std::int64_t(u);
            } else {
              std::from_chars(v.data(), v.data() + v.size(), n);
            }
            row.emplace_back(n);
            break;
          }
          case MYSQL_TYPE_FLOAT: case MYSQL_TYPE_DOUBLE: case MYSQL_TYPE_DECIMAL: case MYSQL_TYPE_NEWDECIMAL: {
            double d = 0;
            std::from_chars(v.data(), v.data() + v.size(), d);
            row.emplace_back(d);
            break;
          }
          default: row.emplace_back(std::move(v));
        }
      }
    }
    co_return r;
  }

 private:
  // Readiness for a _start/_cont call: what it waits for, from net::wait_fd.
  task<int> wait(int status) {
    net::io want{};
    if (status & MYSQL_WAIT_READ) want = want | net::io::read;
    if (status & MYSQL_WAIT_WRITE) want = want | net::io::write;
    std::chrono::milliseconds t{};
    if (status & MYSQL_WAIT_TIMEOUT) t = std::chrono::milliseconds(mysql_get_timeout_value_ms(m_.get()));
    if (want == net::io{}) {
      co_await sleep(t);
      co_return MYSQL_WAIT_TIMEOUT;
    }
    bool timed_out = false;
    net::io got{};
    try {
      got = co_await net::wait_fd(std::intptr_t(mysql_get_socket(m_.get())), want, t);
    } catch (const net_error& e) {
      if (e.code != std::errc::timed_out) throw;
      timed_out = true;
    }
    if (timed_out) co_return MYSQL_WAIT_TIMEOUT;
    int out = 0;
    if ((got & net::io::read) != net::io{}) out |= MYSQL_WAIT_READ;
    if ((got & net::io::write) != net::io{}) out |= MYSQL_WAIT_WRITE;
    co_return out;
  }

  // One network step of a statement: non-blocking start/cont, or the blocking call on the pool (TLS).
  using start_fn = int (*)(int*, MYSQL_STMT*);
  using cont_fn = int (*)(int*, MYSQL_STMT*, int);
  using block_fn = int (*)(MYSQL_STMT*);
  task<int> step(MYSQL_STMT* s, start_fn start, cont_fn cont, block_fn block) {
    if (o_.ssl) co_return co_await offload([&] { return block(s); });
    int err = 0;
    int st = start(&err, s);
    while (st) st = cont(&err, s, co_await wait(st));
    co_return err;
  }

  task<MYSQL_STMT*> prepared(const std::string& sql) {
    if (auto it = stmts_.find(sql); it != stmts_.end()) co_return it->second;
    MYSQL_STMT* s = mysql_stmt_init(m_.get());
    if (!s) throw storage_error(storage_errc::unavailable, "mysql: out of memory");
    int err = 0;
    if (o_.ssl) {
      err = co_await offload([&] { return mysql_stmt_prepare(s, sql.data(), sql.size()); });
    } else {
      int st = mysql_stmt_prepare_start(&err, s, sql.data(), sql.size());
      while (st) st = mysql_stmt_prepare_cont(&err, s, co_await wait(st));
    }
    if (err) stmt_failed(s, false, sql, true);
    // ponytail: dropped wholesale when full, as the sqlite cache
    if (stmts_.size() >= 128) close_statements();
    stmts_.emplace(sql, s);
    co_return s;
  }

  // A statement failed: a server error is classified; a client error means the connection is gone
  // (unknown_outcome once the statement was sent, unavailable before). `own`: s is not cached yet.
  [[noreturn]] void stmt_failed(MYSQL_STMT* s, bool sent, const std::string& sql, bool own = false) {
    unsigned e = mysql_stmt_errno(s);
    std::string msg = mysql_stmt_error(s);
    if (own) mysql_stmt_close(s);
    if (client_error(e) || class_of(e) == storage_errc::unknown_outcome) {
      close();
      throw storage_error(sent ? storage_errc::unknown_outcome : storage_errc::unavailable, "mysql: " + msg);
    }
    throw storage_error(class_of(e), std::format("mysql: {} in \"{}\"", msg, sql));
  }

  // Before sending: an idle connection must have nothing to read. Readable means the server closed
  // it (a restart) or sent an error: unavailable, so the statement is retried on a new connection.
  void check_idle() {
    if (!m_) throw storage_error(storage_errc::unavailable, "mysql: not connected");
#ifdef _WIN32
    WSAPOLLFD p{SOCKET(mysql_get_socket(m_.get())), POLLRDNORM, 0};
    int n = WSAPoll(&p, 1, 0);
#else
    pollfd p{int(mysql_get_socket(m_.get())), POLLIN, 0};
    int n = ::poll(&p, 1, 0);
#endif
    if (n != 0) {
      close();
      throw storage_error(storage_errc::unavailable, "mysql: the server closed the connection");
    }
  }

  void close_statements() {
    for (auto& [sql, s] : stmts_) mysql_stmt_close(s);
    stmts_.clear();
  }
  void close() {
    if (!m_) return;
    close_statements();
    m_.reset();
  }

  mysql_settings o_;
  std::unique_ptr<MYSQL, mysql_closer> m_;
  std::unordered_map<std::string, MYSQL_STMT*> stmts_;
};

}  // namespace detail

mysql_connection::mysql_connection(std::unique_ptr<detail::mysql_core> c) noexcept : c_(std::move(c)) {}
mysql_connection::mysql_connection(mysql_connection&&) noexcept = default;
mysql_connection& mysql_connection::operator=(mysql_connection&&) noexcept = default;
mysql_connection::~mysql_connection() = default;

op<sql_result> mysql_connection::exec(statement_ref s, std::span<const sql_value> params) { return c_->exec(s.text, params); }
op<void> mysql_connection::reset() { return c_->connect(); }

namespace {
task<mysql_connection> connect_new(mysql_settings o) {
  auto c = std::make_unique<detail::mysql_core>(std::move(o));
  co_await c->connect();
  co_return mysql_connection(std::move(c));
}
}  // namespace

op<mysql_connection> mysql_provider::connect() { return connect_new(options); }

task<mysql_provider> mysql_provider::open(const url& u) {
  if (u.scheme != "mysql" && u.scheme != "mariadb") throw config_error("storage URL: expected mysql:// or mariadb://");
  mysql_provider p;
  auto& o = p.options;
  o.host = u.host.empty() ? "127.0.0.1" : u.host;
  if (u.port) o.port = u.port;
  o.user = u.user;
  o.password = u.password;
  o.database = u.path;
  for (auto& [k, v] : u.query) {
    if (k == "pool") continue;  // the engine's
    if (k == "ssl") {
      if (v != "0" && v != "1") throw config_error("storage URL: mysql ssl must be 0 or 1");
      o.ssl = v == "1";
    } else if (k == "ssl_ca") {
      o.ssl_ca = v;
    } else {
      throw config_error(std::format("storage URL: unknown mysql option '{}' (pool, ssl, ssl_ca)", k));
    }
  }
  if (!o.ssl_ca.empty() && !o.ssl) throw config_error("storage URL: mysql ssl_ca needs ssl=1");
  co_return p;
}

}  // namespace cbot::storage
