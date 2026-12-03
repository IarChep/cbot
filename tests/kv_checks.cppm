// Storage contracts shared by the provider tests.
export module cbot.testing.kv;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.roles;
import cbot.testing;

// GCC 16 cannot read back a module interface that defines exported coroutines ("Bad file data"),
// so the bodies live in kv_checks.cpp.

// The KV of the database facade over a role: TTL, incr, versions and compare_and_set, get_many.
export cbot::task<void> check_kv(cbot::storage::database& db, std::string name);
export cbot::task<void> check_kv_versions(cbot::storage::database& db, std::string name);

// A role whose records are SQL tables, pool 1: an atomic batch, db.tx covers KV and SQL, the outer
// database inside db.tx waits for a connection, then fails naming the transaction.
export cbot::task<void> check_tx(cbot::storage::database& db, std::string name);

// The SQL facet contract over the config binding (plan task 6): statements, transactions, both
// batch modes with their error classes, a stopped transaction, parallel statements on the pool.
export cbot::task<void> check_sql(cbot::storage::any_sql& db, std::string name);

// The records facet contract over the config binding (plan task 9): versions, create / replace /
// remove with an expected version, TTL, scan, add, and concurrent compare-and-set loops.
export cbot::task<void> check_records(cbot::storage::any_records& r, std::string name);

// Error classes at the boundary (plan task 12): a duplicate key outside a batch is constraint, a
// syntax error invalid, a statement waiting for a pool whose every connection is leased — timeout.
export cbot::task<void> check_errors(cbot::storage::any_sql& db, std::size_t pool_size, std::string name);

// Schema from types (plan task 16) on a role with SQL: a table is created, a new field adds a column
// and keeps the rows, a changed type fails the start with SQL and changes nothing, that SQL migrates the
// table and keeps the rows, validate lists every difference, a column of the user's is not an error,
// off creates nothing.
export cbot::task<void> check_schema(cbot::storage::role_handle& role, std::string name);
