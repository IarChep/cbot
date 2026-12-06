---
type: object
cluster: modules
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: per-shard module and service construction by constructor parameters; remote<S>; start/stop order
entity: src/modules/inject.cppm
---

# injection and services

The modules and services of one shard, made in that shard's thread in dependency order from their
constructors' parameters (read by reflection); `remote<S>::call` reaches a `[[=cbot::single]]` service
on its home shard.

## Why this shape

A constructor says what a module needs: another module, `tg::api&`, `storage::database&`,
`storage::role<"cache">&`, `cbot::manager<E>&`, `cbot::jobs_t&`, `const M::config&` (from config
`"modules"`), a service `S&`, or anything `bot.provide(obj)` got. A cycle is a compile error. Services
start before modules, their `run()` is spawned then and cancelled after the modules' `stop()`.

## Shape

- `providers` `src/modules/inject.cppm:33`, `shard_env` `:52`, `service_slot` `:74`, `remote` `:122` (`call` `:128`),
  `order_t` `:172`, `run_module_job` `:233`, `shard_set` `:250`

## Connected to

- **owns:** each shard's module and service instances (`shard_set`)
- **joins:** [module-scan](module-scan.md), [config](config.md) (module and service sections), [jobs](../dispatch/jobs.md), [manager](../managers/manager.md), [roles](../storage/roles.md)
- **looks-like-but-is-not:** `cbot::services` ([context](../dispatch/handler-context.md)), the library's per-shard bundle

## If you change this

- **Hits:** start and stop order of every bot; [harness](../testing/harness.md) (builds `shard_set` the same way); `test_services`, `test_entry`, `bench_services`; `../../docs/services.md`
- **Does not hit:** routing tables

## Surfaces

| Surface | Role |
|---|---|
| bot authors | constructors, `provide` |

## See

- Source: `src/modules/inject.cppm`, `src/modules/inject.cpp`
