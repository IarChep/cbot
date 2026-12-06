# Entity managers

A manager is a typed cache of one kind of entity over its storage collection: `get` a copy, change
an entity with `update`, `insert`, `remove`, search with `query`. There is one manager per entity type
per shard, made on first use — nothing to register (design: spec part F of
`docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, plan `docs/superpowers/plans/2026-12-04-cbot-phase4d-managers.md`).

```cpp
struct [[=cbot::entity("users")]] user {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  int points = 0;
};

auto& users = c.manager<user>();                       // or j.manager<user>() in a job, or a constructor's cbot::manager<user>&
std::optional<user> u = co_await users.get(id);        // a copy; a cache hit does no I/O and makes no coroutine frame
co_await users.update(id, [](user& u) { u.points += 5; });
bool created = co_await users.insert(user{.id = id, .name = "Ann"});   // false: the key exists
bool removed = co_await users.remove(id);              // false: it was absent
```

An entity is an aggregate with exactly one `[[=cbot::key]]` field (an integer or `std::string`). It is
checked at compile time: it must be `shard_transferable` (owning fields: no views, pointers or
references) and JSON-serializable. A struct of scalars and optional scalars is stored as a table with a
column per field; anything else as one JSON value per key.

## The model

- **Owner.** Each entity lives on one shard, chosen from its key (`shard_of(key, N)`; a string key by its
  hash). Chats are pinned to shards by the same function, so an entity keyed by a user's id is local to
  that user's private chat. A call from another shard is sent to the owner (`on_shard`): `get`, `insert`,
  `remove` are one round trip, `update` two. Only the owner caches the entity.
- **Turns.** Changes to one entity run one at a time, in arrival order (FIFO per key); different entities
  change in parallel. `get` never waits for a turn: it returns the last committed state.
- **Copies.** `get` returns a copy. `update` gives the function a reference to a *working copy*, valid only
  inside the function; the cache itself is never handed out.

## Guarantees of `update`

```cpp
co_await users.update(id, [](user& u) { u.points += 5; });                  // void(T&)
co_await users.update(id, [&](user& u) -> cbot::task<> {                    // task<void>(T&): I/O inside
  u.avatar = co_await download(u.avatar_url);
});
```

- **All or nothing.** The function changes a copy; then the storage gets it; then the cache. If the
  function throws, or the write fails, neither the cache nor the storage changes. A write whose outcome is
  unknown (the connection broke after sending) drops the cached entity: the next `get` reads the storage.
- **A stop** (the bot shutting down, a cancelled handler) during the function rolls the turn back; once the
  function has returned, the write and the cache change finish even if the caller is stopped.
- **An asynchronous function holds the entity's turn** until it returns, at most the entity's
  `turn_timeout` (30 s by default): then `timeout_error`, rolled back.
- **The function may run more than once.** With a `[[=cbot::version]]` field the write is a
  compare-and-set: if someone changed the row past this manager, the entity is read again and the
  function runs again, up to 3 times, then `storage_error` (`conflict`). Keep side effects (messages,
  other writes) out of the function; do them after `update` returns.
- **An absent entity**: `storage_error` (`not_found`).

### No dialog inside an update

`ask()` inside an `update` throws `std::logic_error`, as inside `db.tx`: a turn held while a user thinks
would block the entity for minutes, and a restart loses an unfinished dialog anyway. Collect the answers
first, then write once — the literature bot's registration (`bot/src/lit/signup.cpp`):

```cpp
auto fio = co_await c.ask<std::string>("Фамилия Имя?", {.check = valid_name});
auto grade = co_await c.ask<pick_grade>("Ваш класс?", {.keyboard = grades.build()});
student rec;
rec.id = c.user().id;
// ... fields from the answers
if (!co_await c.manager<student>().insert(rec)) {
  // registered meanwhile (another chat): keep that record — overwriting it could undo a teacher's ban
}
```

An `update` cannot start inside another `update` (of any manager) or inside `db.tx` either
(`std::logic_error`): two turns waiting for each other would never end. Change two entities with two
`update` calls one after the other. `get` inside an `update` is fine.

## Policies

Annotations on the entity type (one manager per type, so one policy):

```cpp
struct [[=cbot::entity("users"), =cbot::cache(100'000), =cbot::ttl(1h), =cbot::write_behind(5s),
         =cbot::preload, =cbot::turn_timeout(10s)]] user { ... };
```

| annotation | default | meaning |
|---|---|---|
| `cache(n)` | 10 000 | entities kept per shard, evicted by SIEVE; `cache(0)`: no cache (every `get` reads the storage) |
| `ttl(d)` | none | a cached entity is read again once older than `d` |
| `write_behind(d)` | write-through | `update` returns once the cache has the change; the storage gets it within `d` |
| `preload` | off | each shard loads its own entities when the bot starts (small reference tables) |
| `turn_timeout(d)` | 30 s | the longest an asynchronous `update` holds its turn |

An entity in a turn, or with a change not written yet, is never evicted and never expires by `ttl`.

**write_behind** trades safety for speed, so it is off by default and the bot logs the loss window at
start (`manager 'users': write_behind 5s — a crash loses up to that much of its changes`). Several
changes of one entity within the interval are one write of the last value. A write that fails keeps the
entity changed and is tried again at the next interval (logged). When the bot stops, every changed entity
is written before the storage closes; what the storage still refuses then is logged as lost. `remove` and
`insert` are written at once. An entity with a `[[=cbot::version]]` field cannot use `write_behind` (a
conflict found at the flush could not run the function again): a compile error.

## Search and iteration

```cpp
auto top = co_await users.query("SELECT * FROM cbot_users ORDER BY points DESC LIMIT ?", 10);
co_await users.for_each([](const user& u) { ... });                  // or task<void>(const user&)
```

Both read the **storage**, not the caches: they see the entities of every shard, each once, and they do
not see `write_behind` changes not written yet. `query` needs a role that keeps the entity as a SQL table
(else `storage_error`, `unsupported`); its `?` count is checked at compile time. `for_each` reads the
whole collection first, then calls the function on the calling shard.

## Loads

Concurrent `get` of one missing entity read it once and share the result or the error (singleflight);
an error is not cached. With a SQL table, the misses of one loop turn are read together with one
`SELECT ... WHERE key IN (...)` (DataLoader); a failed batch fails each of its callers.

## Where it is stored

The entity's collection is named by `cbot::entity("users")`: by default the table `cbot_users` (or the
key prefix `users:`) in the role `default`. The config overrides the role, the table and the schema mode:

```json
"collections": { "users": { "role": "default", "table": "bot_users" } }
```

The table is created from the type, and missing columns are added (the storage's schema mode). See
`docs/storage-providers.md` for the storage underneath.
