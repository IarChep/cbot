---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: storage::database facade (KV + SQL) over a role; static_database<P>; shard_storage, role<"name">
entity: src/storage/database.cppm
---

# storage::database

The facade a handler uses: KV calls (`get`/`put`, JSON values) and SQL calls (`exec`, `one`, `tx`) over a
role. `static_database<P>` binds a provider in code (no indirect call); `shard_storage` holds every role
of a shard; `role<"cache">` names one in a constructor.

## Why this shape

One API (`db_api<D>`) over two bindings: config (dynamic, one indirect call) and static. Arguments are
copied into the request before the first suspension, so temporaries are fine.

## Shape

- `kv_opts` `src/storage/database.cppm:21`, `db_api` `:91`, `database` `:287` (`tx` `:304`), `static_database` `:346`, `shard_storage` `:405`, `role` `:442`

## Connected to

- **owns:** nothing; views a [roles](roles.md) handle
- **joins:** [sql-engine](sql-engine.md), [records](records.md), [context](../dispatch/handler-context.md) (`c.db()`), [injection](../modules/injection.md) (`storage::database&`, `role<...>&`)
- **looks-like-but-is-not:** [collection](collection.md) (typed, named key spaces)

## If you change this

- **Hits:** handlers' storage API; `../../docs/storage-providers.md`; `test_database`, `test_storage`
- **Does not hit:** manager caching ([manager](../managers/manager.md) goes through collections)

## Surfaces

| Surface | Role |
|---|---|
| handlers, services | `c.db()`, injected roles |

## See

- Source: `src/storage/database.cppm`, `src/storage/database.cpp`
