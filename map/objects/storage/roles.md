---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: roles (default, cache, persistent, ...), the storage one URL opens on one shard; provider registry
entity: src/storage/roles.cppm
---

# roles

A role is the storage one URL opens on one shard: the provider and what the library builds over it (SQL
engine and pool, records over SQL), behind the config binding. Config: `"storage": {"default": URL,
"cache": URL, ...}` or one URL; `CBOT__STORAGE__<ROLE>` overrides.

## Why this shape

Providers are registered by type: built-ins in `providers/builtin.cpp` (the only place that knows them),
others with `register_provider<P>` or found by the scan. Each shard opens its own role handles.

## Shape

- `role_handle` `src/storage/roles.cppm:16`, `provider_holder` `:74`, `holder_factory` `:105`; built-ins `src/storage/providers/builtin.cpp`

## Connected to

- **owns:** a [provider](provider.md) instance, a [sql-engine](sql-engine.md), [records](records.md)
- **joins:** [config](../modules/config.md), [database](database.md) (`shard_storage`, `role<"name">`)

## If you change this

- **Hits:** startup of every bot (storage opens before modules); `test_storage`, `test_config`
- **Does not hit:** collections' names and types

## Surfaces

| Surface | Role |
|---|---|
| operators | storage URLs |

## See

- Source: `src/storage/roles.cppm`, `src/storage/roles.cpp`
