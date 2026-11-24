// Probe (plan 4c, task 0): MariaDB Connector/C non-blocking API driven by poll() on mysql_get_socket
// — the shape the event-loop driver will take: connect by IP, prepared statements with `?`.
//   g++ -std=c++23 -O2 mariadb_nb.cpp -I/usr/include/mysql -lmariadb -o /tmp/mariadb_nb
//   /tmp/mariadb_nb 127.0.0.1 33069
#include <mysql.h>
#include <poll.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static int waits = 0;  // how often a _start/_cont call returned "wait": proof it did not block

// Waits for what `status` asks (MYSQL_WAIT_READ / WRITE / TIMEOUT) and returns what happened.
static int wait_for(MYSQL* m, int status) {
  ++waits;
  pollfd p{mysql_get_socket(m), 0, 0};
  if (status & MYSQL_WAIT_READ) p.events |= POLLIN;
  if (status & MYSQL_WAIT_WRITE) p.events |= POLLOUT;
  if (status & MYSQL_WAIT_EXCEPT) p.events |= POLLPRI;
  int timeout = (status & MYSQL_WAIT_TIMEOUT) ? int(mysql_get_timeout_value_ms(m)) : -1;
  int n = poll(&p, 1, timeout);
  if (n == 0) return MYSQL_WAIT_TIMEOUT;
  int out = 0;
  if (p.revents & POLLIN) out |= MYSQL_WAIT_READ;
  if (p.revents & POLLOUT) out |= MYSQL_WAIT_WRITE;
  if (p.revents & POLLPRI) out |= MYSQL_WAIT_EXCEPT;
  return out;
}
static void die(MYSQL* m, const char* what) {
  std::fprintf(stderr, "%s: %s\n", what, mysql_error(m));
  std::exit(1);
}
static void die_stmt(MYSQL_STMT* s, const char* what) {
  std::fprintf(stderr, "%s: %s\n", what, mysql_stmt_error(s));
  std::exit(1);
}

// Runs one prepared statement with one text parameter; returns the rows of a one-column result.
static int run(MYSQL* m, MYSQL_STMT* s, const char* sql, const char* param, bool prepare) {
  int err = 0, st;
  if (prepare) {
    st = mysql_stmt_prepare_start(&err, s, sql, std::strlen(sql));
    while (st) st = mysql_stmt_prepare_cont(&err, s, wait_for(m, st));
    if (err) die_stmt(s, "prepare");
  }
  MYSQL_BIND b{};
  unsigned long len = param ? std::strlen(param) : 0;
  if (param) {
    b.buffer_type = MYSQL_TYPE_STRING;
    b.buffer = const_cast<char*>(param);
    b.buffer_length = len;
    b.length = &len;
    if (mysql_stmt_bind_param(s, &b)) die_stmt(s, "bind");
  }
  st = mysql_stmt_execute_start(&err, s);
  while (st) st = mysql_stmt_execute_cont(&err, s, wait_for(m, st));
  if (err) die_stmt(s, "execute");
  int rows = 0;
  if (mysql_stmt_field_count(s) > 0) {
    char buf[64];
    unsigned long out_len = 0;
    MYSQL_BIND r{};
    r.buffer_type = MYSQL_TYPE_STRING;
    r.buffer = buf;
    r.buffer_length = sizeof buf;
    r.length = &out_len;
    if (mysql_stmt_bind_result(s, &r)) die_stmt(s, "bind result");
    st = mysql_stmt_store_result_start(&err, s);
    while (st) st = mysql_stmt_store_result_cont(&err, s, wait_for(m, st));
    if (err) die_stmt(s, "store");
    for (;;) {  // rows are buffered by store_result: fetch does not touch the socket
      int f = mysql_stmt_fetch(s);
      if (f == MYSQL_NO_DATA) break;
      if (f != 0 && f != MYSQL_DATA_TRUNCATED) die_stmt(s, "fetch");
      ++rows;
    }
    mysql_stmt_free_result(s);
  }
  return rows;
}

static void query(MYSQL* m, const char* sql) {
  int err = 0;
  int st = mysql_real_query_start(&err, m, sql, std::strlen(sql));
  while (st) st = mysql_real_query_cont(&err, m, wait_for(m, st));
  if (err) die(m, sql);
}

int main(int argc, char** argv) {
  MYSQL* m = mysql_init(nullptr);
  mysql_options(m, MYSQL_OPT_NONBLOCK, nullptr);
  MYSQL* ret = nullptr;
  int st = mysql_real_connect_start(&ret, m, argv[1], "root", "", nullptr, unsigned(std::atoi(argv[2])), nullptr, 0);
  while (st) st = mysql_real_connect_cont(&ret, m, wait_for(m, st));
  if (!ret) die(m, "connect");
  int connect_waits = waits;
  query(m, "CREATE DATABASE IF NOT EXISTS probe");
  query(m, "CREATE TABLE IF NOT EXISTS probe.kv(k VARCHAR(255) PRIMARY KEY, v BIGINT NOT NULL)");
  MYSQL_STMT* ins = mysql_stmt_init(m);
  constexpr int n = 2000;
  const char* upsert = "INSERT INTO probe.kv VALUES(?, 1) ON DUPLICATE KEY UPDATE v = v + 1";
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < n; ++i) run(m, ins, upsert, "a", i == 0);
  auto t1 = std::chrono::steady_clock::now();
  MYSQL_STMT* sel = mysql_stmt_init(m);
  int rows = run(m, sel, "SELECT v FROM probe.kv WHERE k = ? AND 'x?' <> ''", "a", true);
  mysql_stmt_close(ins);
  mysql_stmt_close(sel);
  std::printf("connect waited %d times; %.1f us per prepared upsert; select rows %d; total waits %d\n",
              connect_waits, std::chrono::duration<double, std::micro>(t1 - t0).count() / n, rows, waits);
  mysql_close(m);
}
