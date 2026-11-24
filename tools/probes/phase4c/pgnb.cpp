// Probe (plan 4c): libpq non-blocking protocol driven by poll() on PQsocket — the shape the
// event-loop driver will take — and pipeline mode against one round trip per statement.
//   g++ -std=c++23 -O2 pgnb.cpp -lpq -o /tmp/pgnb && /tmp/pgnb "host=127.0.0.1 port=54330 user=postgres"
#include <libpq-fe.h>
#include <poll.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

static void wait(PGconn* c, short ev) {
  pollfd p{PQsocket(c), ev, 0};
  poll(&p, 1, 5000);
}
static void die(PGconn* c, const char* what) {
  std::fprintf(stderr, "%s: %s\n", what, PQerrorMessage(c));
  std::exit(1);
}
// One statement: send, flush, then read until the result is complete — never blocking in libpq.
static void one(PGconn* c, const char* sql, const char* arg) {
  const char* vals[] = {arg};
  if (!PQsendQueryParams(c, sql, arg ? 1 : 0, nullptr, vals, nullptr, nullptr, 0)) die(c, "send");
  while (int f = PQflush(c)) {
    if (f < 0) die(c, "flush");
    wait(c, POLLOUT | POLLIN);
    if (!PQconsumeInput(c)) die(c, "consume");
  }
  for (;;) {
    while (PQisBusy(c)) {
      wait(c, POLLIN);
      if (!PQconsumeInput(c)) die(c, "consume");
    }
    PGresult* r = PQgetResult(c);
    if (!r) break;
    if (PQresultStatus(r) != PGRES_TUPLES_OK && PQresultStatus(r) != PGRES_COMMAND_OK) die(c, "result");
    PQclear(r);
  }
}

int main(int argc, char** argv) {
  PGconn* c = PQconnectStart(argv[1]);
  if (!c || PQstatus(c) == CONNECTION_BAD) die(c, "connectStart");
  for (auto st = PGRES_POLLING_WRITING; st != PGRES_POLLING_OK;) {
    if (st == PGRES_POLLING_FAILED) die(c, "connectPoll");
    wait(c, st == PGRES_POLLING_READING ? POLLIN : POLLOUT);
    st = PQconnectPoll(c);
  }
  if (PQsetnonblocking(c, 1) != 0) die(c, "setnonblocking");
  one(c, "CREATE TEMP TABLE kv(k text primary key, v bigint)", nullptr);
  constexpr int n = 2000;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < n; ++i) one(c, "INSERT INTO kv VALUES($1, 1) ON CONFLICT(k) DO UPDATE SET v = kv.v + 1", "a");
  auto t1 = std::chrono::steady_clock::now();
  // pipeline: send all, one sync, then read all results
  if (!PQenterPipelineMode(c)) die(c, "pipeline");
  const char* vals[] = {"b"};
  for (int i = 0; i < n; ++i)
    if (!PQsendQueryParams(c, "INSERT INTO kv VALUES($1, 1) ON CONFLICT(k) DO UPDATE SET v = kv.v + 1", 1, nullptr, vals,
                           nullptr, nullptr, 0))
      die(c, "pipeline send");
  if (!PQpipelineSync(c)) die(c, "sync");
  int results = 0, syncs = 0;
  while (syncs == 0) {
    while (int f = PQflush(c)) {
      if (f < 0) die(c, "flush");
      wait(c, POLLOUT | POLLIN);
      if (!PQconsumeInput(c)) die(c, "consume");
    }
    while (PQisBusy(c)) {
      wait(c, POLLIN);
      if (!PQconsumeInput(c)) die(c, "consume");
    }
    PGresult* r = PQgetResult(c);
    if (!r) continue;  // end of one statement's results
    auto s = PQresultStatus(r);
    if (s == PGRES_PIPELINE_SYNC) ++syncs;
    else if (s == PGRES_COMMAND_OK) ++results;
    else die(c, "pipeline result");
    PQclear(r);
  }
  auto t2 = std::chrono::steady_clock::now();
  PQexitPipelineMode(c);
  auto us = [](auto d) { return std::chrono::duration<double, std::micro>(d).count(); };
  std::printf("one by one: %.1f us/statement; pipeline: %.1f us/statement (%d results)\n", us(t1 - t0) / n,
              us(t2 - t1) / n, results);
  PQfinish(c);
}
