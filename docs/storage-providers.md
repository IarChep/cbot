# Writing a storage provider

A storage provider connects cbot to a database. It is a plain struct that satisfies one or both
*facet* concepts of `cbot.storage`; everything above them — connection pool, transactions, retries,
key-value with versions and TTL, collections, schema from types, roles, the `c.db()` facade — is
written once in the library for every database (design: `docs/superpowers/specs/2026-11-25-cbot-storage-plugins-design.md`).
No `virtual`, no knowledge of the library's tables, FSM or buttons.

## The two facets

**`sql`** — a SQL database. The provider gives a connection and a description of its dialect:

```cpp
struct my_sql {
  static constexpr cbot::storage::sql_dialect dialect = {/* placeholders, BEGIN/COMMIT, types, ... */};
  struct connection {
    cbot::storage::op<cbot::storage::sql_result> exec(cbot::storage::statement_ref s, std::span<const cbot::storage::sql_value> params);
    cbot::storage::op<void> reset();  // back to a clean idle state, no open transaction
  };
  cbot::storage::op<connection> connect();
  static cbot::task<my_sql> open(const cbot::storage::url& u);
};
```

The library pools connections (`?pool=N`), runs transactions with the dialect's statements, sends a
pipeline when the connection has `pipeline(...)`, keeps prepared statements by `statement_ref::id`,
and builds the record facet (key-value, collections) over SQL tables. Built-in examples:
`lib/src/storage/providers/sqlite.cpp`, `postgres.cpp`, `mysql.cpp`.

**`records`** — values by key with a version (Redis, a document store, memory). The provider gives
record spaces (a key prefix or a table each):

| call | returns | contract |
|---|---|---|
| `get(key, opts)` | `op<optional<record>>` | live records only (expired ones are absent) |
| `put(key, value, ttl, opts)` | `op<uint64_t>` | the new version; `ttl` 0 = forever |
| `create(key, value, ttl, opts)` | `op<bool>` | false: the key exists |
| `replace(key, value, version, ttl, opts)` | `op<bool>` | false: another version (or absent) |
| `remove(key, expected, opts)` | `op<bool>` | false: absent, or `expected` given and different |
| `add(key, delta, opts)` | `op<int64_t>` | atomic; absent counts as 0; a non-integer value is `invalid` |
| `scan(prefix, opts)` | `op<vector<pair<string, record>>>` | sorted by key, live only, keys without the space's prefix |

Versions only grow: every write gives a version greater than any the key had, also after a remove
(no ABA: a compare-and-set on a version read before the remove must fail). `caps` says what the
provider supports (`ttl`, `cas`, ...). Built-in examples: `memory.cpp`, `redis.cpp`, `tiered.cpp`.

## Rules the library relies on

- **`op<R>`**: return a value that is already there (a hit in memory, a cache) as `op<R>(value)` —
  no coroutine frame — and a `task<R>` otherwise. Await-once, like a task.
- **One instance per shard.** `open(url)` runs on every shard; an instance is used by its shard's
  thread only. State shared between shards needs its own synchronization (the example below uses a
  mutex; `memory` sends work to the shard that owns a partition).
- **Never block the shard's thread.** Sockets go through `cbot::net::wait_fd` / `tcp_socket`, DNS
  through `net::resolve`, a blocking client library through `cbot::offload`.
- **Errors are `storage_error` with a class** (`storage_errc`): `unavailable` — certainly not
  performed (the connection broke before sending), `unknown_outcome` — it broke after sending,
  `conflict`, `not_found`, `already_exists`, `constraint`, `invalid`, `timeout`, `unsupported`. The
  library retries after reconnecting: `unavailable` always, `unknown_outcome` only for idempotent
  calls (`get`, `scan`, `put`, `remove` without a version); `add`, `create`, `replace` and SQL go back to
  the caller. **A provider never retries by itself**, and never reports success for a write the
  database has not committed.
- **A stopped call** (a handler's time limit, the bot stopping) must not leave a connection in the
  middle of the protocol: `reset()` is called before the connection is leased again.
- **No password in a message.** `url::text` may hold one; `parse_url` errors never quote it.
- **What else the database can do** (Lua, LISTEN, aggregations) stays reachable: a role gives the
  provider object back with `role.as<my_provider>()` (`nullptr` if the role is another provider).

## Registering

```cpp
cbot::storage::register_provider<my_provider>("mine");  // before the bot runs
```

or mark the struct `[[=cbot::storage_provider("mine")]]` inside the namespace `cbot::bot<^^ns>` scans.
The config then names it in a URL: `"storage": {"default": "mine://host/db?pool=4"}`.

## Checking it

`cbot::storage::testing::check_provider(url, options)` (`import cbot.testing.storage;`) runs the
same suite the built-in providers pass — the facade's key-value (TTL, `incr`, versions, CAS),
records, SQL with transactions and both batch modes, error classes, schema from types, a stopped
call, concurrency — and with `.threads = 4` the same counter raised by compare-and-set loops on
four shards at once. Point it at a database for tests: it deletes what it finds in the spaces it
uses and drops its own tables. It prints every failure and `<name>: N checks, M failed`.

## Example: records in a `std::map`

A complete provider (a toy: one map per URL in the process, behind a mutex) and its check. This
block is compiled and run as the test `test_storage_example` (`lib/CMakeLists.txt` extracts it).

<!-- example: test_storage_example -->
```cpp
import std;
import cbot.core;
import cbot.error;
import cbot.storage;
import cbot.storage.roles;
import cbot.testing.storage;

using namespace cbot::storage;

// The records of every role with the same URL, shared by the shards (hence the lock).
struct toy_store {
  struct entry {
    std::string value;
    std::uint64_t version;
    cbot::clock::time_point expires;
  };
  std::mutex m;
  std::map<std::string, entry> data;  // "<space>\x1f<key>"
  std::uint64_t last_version = 0;     // grows on every write: no version comes back after a remove
};

struct toy_space {
  std::shared_ptr<toy_store> s;
  std::string prefix;  // "<space>\x1f"

  toy_store::entry* live(std::string_view k) {
    auto it = s->data.find(prefix + std::string(k));
    if (it == s->data.end()) return nullptr;
    if (it->second.expires > cbot::now()) return &it->second;
    s->data.erase(it);
    return nullptr;
  }
  std::uint64_t write(std::string_view k, std::string v, std::chrono::milliseconds ttl) {
    auto expires = ttl.count() > 0 ? cbot::now() + ttl : cbot::clock::time_point::max();
    s->data.insert_or_assign(prefix + std::string(k), toy_store::entry{std::move(v), ++s->last_version, expires});
    return s->last_version;
  }

  op<std::optional<record>> get(std::string_view k, record_opts) {
    std::lock_guard lock(s->m);
    auto* e = live(k);
    return e ? std::optional<record>(record{e->value, e->version}) : std::nullopt;
  }
  op<std::uint64_t> put(std::string_view k, std::string v, std::chrono::milliseconds ttl, record_opts) {
    std::lock_guard lock(s->m);
    return write(k, std::move(v), ttl);
  }
  op<bool> create(std::string_view k, std::string v, std::chrono::milliseconds ttl, record_opts) {
    std::lock_guard lock(s->m);
    return !live(k) && write(k, std::move(v), ttl);
  }
  op<bool> replace(std::string_view k, std::string v, std::uint64_t version, std::chrono::milliseconds ttl, record_opts) {
    std::lock_guard lock(s->m);
    auto* e = live(k);
    return e && e->version == version && write(k, std::move(v), ttl);
  }
  op<bool> remove(std::string_view k, std::optional<std::uint64_t> expected, record_opts) {
    std::lock_guard lock(s->m);
    auto* e = live(k);
    if (!e || (expected && e->version != *expected)) return false;
    s->data.erase(prefix + std::string(k));
    return true;
  }
  op<std::int64_t> add(std::string_view k, std::int64_t delta, record_opts) {
    std::lock_guard lock(s->m);
    auto* e = live(k);
    std::int64_t n = 0;
    if (e && std::from_chars(e->value.data(), e->value.data() + e->value.size(), n).ec != std::errc())
      throw cbot::storage_error(cbot::storage_errc::invalid, "toy: add on a value that is not an integer");
    auto expires = e ? e->expires : cbot::clock::time_point::max();
    n += delta;
    write(k, std::to_string(n), {});
    s->data[prefix + std::string(k)].expires = expires;  // add keeps the record's expiry
    return n;
  }
  op<std::vector<std::pair<std::string, record>>> scan(std::string_view p, record_opts) {
    std::lock_guard lock(s->m);
    std::vector<std::pair<std::string, record>> out;
    auto from = prefix + std::string(p);
    for (auto it = s->data.lower_bound(from); it != s->data.end() && it->first.starts_with(from); ++it)
      if (it->second.expires > cbot::now()) out.emplace_back(it->first.substr(prefix.size()), record{it->second.value, it->second.version});
    return out;
  }
};

struct toy_provider {
  static constexpr capabilities caps{.ttl = true, .cas = true};
  using space = toy_space;
  std::shared_ptr<toy_store> store;

  static cbot::task<toy_provider> open(const url& u) {
    static std::mutex m;
    static std::map<std::string, std::shared_ptr<toy_store>> stores;  // one per URL
    std::lock_guard lock(m);
    auto& s = stores[u.host + u.path];
    if (!s) s = std::make_shared<toy_store>();
    co_return toy_provider{s};
  }
  op<toy_space> open_space(space_spec sp) { return toy_space{store, sp.name + '\x1f'}; }
};

int main() {
  register_provider<toy_provider>("toy");
  auto one = testing::check_provider("toy://local/a");
  auto four = testing::check_provider("toy://local/b", {.threads = 4});
  return one.ok() && four.ok() ? 0 : 1;
}
```
