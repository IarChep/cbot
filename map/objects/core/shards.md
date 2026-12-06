---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: N threads with a loop each, a chat pinned to one shard; on_shard, frozen, foreign, shared
entity: src/core/shard.cppm
---

# shards

`cbot::shards`: N threads with one `event_loop` each; a chat is pinned to one shard, so shard state is
touched by one thread only.

## Why this shape

Share-nothing per shard (Seastar-like): no locks on the update path. Crossing shards is explicit and
checked at compile time: `on_shard` refuses view arguments; `frozen<T>` shares an immutable value,
`foreign<P>` keeps an object home, `[[=cbot::shard_safe]]` vouches for a type (research spec
cross-shard-transfer).

## Shape

- `shards` `src/core/shard.cppm:46`, `shard_options` `:36`; `shard_id()` / `t_shard` `:99`, `:104`
- `on_shard(n, f, args...)` `:529`; `frozen` `:326` / `freeze` `:359`; `shared<T>` `:586`; `foreign` `:646`
- annotations `shard_local` `:25`, `shard_safe` `:30`, `shard_key` `:34` (picks a persistent job's shard)

## Connected to

- **owns:** one [event-loop](event-loop.md) per thread, the shared blocking pool
- **joins:** [dispatcher](../dispatch/dispatcher.md) (`route_update` sends an update to its chat's shard), [manager](../managers/manager.md) (owner shard per key), [jobs](../dispatch/jobs.md) (`shard_key`)
- **looks-like-but-is-not:** [manager](../managers/manager.md) owner shards, which pick by entity key, not by chat

## If you change this

- **Hits:** `shard_of` changes which shard owns a chat: dispatcher routing, antiflood buckets, manager
  owners; `test_shard`, `test_transfer`, `_n4` test variants (`cmake/CbotTargets.cmake`)
- **Does not hit:** single-shard tests (`threads = 1`)

## Surfaces

| Surface | Role |
|---|---|
| `cbot::bot`, `fake_bot` | run the shards |
| user services | `remote<S>::call`, `on_shard` |

## See

- Source: `src/core/shard.cppm`, `src/core/shard.cpp`
