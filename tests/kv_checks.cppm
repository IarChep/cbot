// The kv_store contract (TTL, incr), shared by every adapter's test.
export module cbot.testing.kv;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql_store;
import cbot.testing;

// GCC 16 cannot read back a module interface that defines exported coroutines ("Bad file data"),
// so the bodies live in kv_checks.cpp.

// The kv_store contract: TTL, incr, versions and compare_and_set, get_many/set_many.
export cbot::task<void> check_kv(cbot::storage::kv_store& kv, std::string name);
export cbot::task<void> check_kv_versions(cbot::storage::kv_store& kv, std::string name);

// sql_store: transactions cover KV and SQL; a statement outside an open transaction waits, then fails.
export cbot::task<void> check_store(cbot::storage::sql_store& db, std::string name);
