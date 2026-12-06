---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: storage providers as concepts (sql / records facets); memory, sqlite, postgres, mysql, redis, tiered; url
entity: src/storage/storage.cppm
---

# storage provider

A provider is a type that satisfies a facet concept: `sql_provider` (connections that run statements)
and/or `records_provider` (a key-value record space), plus `static task<P> open(const url&)`. Built-in:
`memory`, `sqlite`, `postgres`, `mysql`, `redis`, `tiered`.

## Why this shape

Concepts, not a base class: the static binding has no virtual calls; the config binding adds one
indirect call per user operation. The dialect is data (`sql_dialect`), so statement builders have no
`if postgres`. `op<R>` is a ready value or a task, so a memory hit needs no coroutine frame.
SQLite has no socket: its calls go through `offload` ([event-loop](../core/event-loop.md)).

## Shape

- `url` `src/storage/storage.cppm:78`, `sql_dialect` `:122`, `sql_connection` `:176`, `sql_provider` `:182`,
  `records_space` `:190`, `records_provider` `:202`, `storage_provider_type` `:248`
- built-ins `src/storage/providers/` (`builtin_providers` `builtin.cppm:24`); `tiered:<cache>+<persistent>[?ttl=]` `tiered.cppm`
- user providers: `[[=cbot::storage_provider]]` found by [module-scan](../modules/module-scan.md), or `register_provider<P>`

## Connected to

- **owned-by:** [roles](roles.md) (one provider per role and shard)
- **joins:** [pool](pool.md), [sql-engine](sql-engine.md), [records](records.md), [storage-checks](../testing/storage-checks.md) (the conformance suite)
- **looks-like-but-is-not:** a [collection](collection.md) (a named typed key space over a role)

## If you change this

- **Hits:** every provider and its conformance (`check_provider`); `test_storage*`, `test_postgres`, `test_mysql`, `test_redis`, `test_database`; `../../docs/storage-providers.md`
- **Does not hit:** [manager](../managers/manager.md) policy

## Surfaces

| Surface | Role |
|---|---|
| operators | pick by URL (`sqlite:cbot.db`, `postgres://...`) |
| provider authors | implement the concepts |

## See

- Source: `src/storage/storage.cppm`, `src/storage/providers/`
