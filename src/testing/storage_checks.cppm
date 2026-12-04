// The storage plugin conformance suite (storage spec 4.7): what every provider must do, checked the
// same way for the built-in ones and for a plugin of yours (docs/storage-providers.md):
//   int main() {
//     cbot::storage::register_provider<my_provider>("mine");
//     return cbot::storage::testing::check_provider("mine://test").ok() ? 0 : 1;
//   }
// Point it at a database for tests: it deletes what it finds in the spaces it uses (the facade's
// KV, the record space cbot_check) and drops its tables (cbot_check_*, cbot_sch*, pipe_t, tx_t).
export module cbot.testing.storage;
import std;

export namespace cbot::storage::testing {

struct check_options {
  // Shards with the role open: shard 0 runs the suite, then every shard runs read-version /
  // compare-and-set / retry loops on one counter at once (the total must be exact). 1 and 4 cover
  // a bot with one thread and one with several.
  std::size_t threads = 1;
  std::string name = {};  // in every message; default: the URL's scheme
};

struct check_report {
  int checks = 0;
  int failed = 0;
  std::vector<std::string> failures;  // the failed checks' messages
  bool ok() const noexcept { return checks > 0 && failed == 0; }
};

// Opens `url` as the role "default" on o.threads shards (threads of its own: call it outside a
// coroutine; a loop on the calling thread is fine) and checks, as far as the provider has them:
//  - the facade's KV: TTL, incr (also 50 at once), versions and compare_and_set (no ABA), get_many;
//  - SQL: statements, typed values, transactions (commit, rollback, a stopped one rolls back and
//    frees its connection), both batch modes with their error classes, statements in parallel on
//    the pool; error classes (constraint, invalid, timeout of a pool whose connections are all
//    leased); a transaction holding the KV when records are SQL tables (with ?pool=1);
//  - schema from types: create, add a column, a changed type fails with SQL, validate, off;
//  - records: versions, create / replace / remove with a version, TTL, scan, add, and concurrent
//    compare-and-set loops; synthesized from SQL when the provider has no records of its own.
// Prints every failure and "<name>: N checks, M failed".
check_report check_provider(std::string url, check_options o = {});

}  // namespace cbot::storage::testing
