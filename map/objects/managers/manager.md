---
type: object
cluster: managers
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: cbot::manager<T>, a typed cache of entities per shard; owner shard per key; FIFO turns; update on a copy
entity: src/manager/manager.cppm
---

# manager

`cbot::manager<T>`: a typed cache of entities over their [collection](../storage/collection.md), one per
entity type per shard; each key has one owner shard.

## Why this shape

Changes to one entity run one at a time (turns, FIFO per key), different entities in parallel.
`update(k, f)` works on a copy: `f` changes it, storage gets it, then the cache does; a throw or a failed
write changes neither. `get()` returns a copy, never waits for a turn, and a hit costs no I/O and no
frame. A key owned by another shard is one `on_shard` round trip. `ask()` inside `update` is refused
(transaction mark). Measured: `mgr_update` 257-277 ns against a ~230 target (not met; plan 4d journal).

## Shape

- `manager_set` `src/manager/manager.cppm:43` (`get<T>()` `:51`), `manager` `:68` (`open` `:84`, preload `:97`, `get` `:122`, `update` `:159`); turns: `async_mutex` per key (`turn_awaiter`)

## Connected to

- **owns:** a [sieve-cache](sieve-cache.md), per-key turns
- **owned-by:** `manager_set` per shard (`services::managers`)
- **joins:** [entity-policy](entity-policy.md), [collection](../storage/collection.md), [shards](../core/shards.md), [sync](../core/sync.md), [context](../dispatch/handler-context.md) (`c.manager<T>()`), [injection](../modules/injection.md) (`manager<E>&`)
- **looks-like-but-is-not:** [update-queue](../dispatch/update-queue.md) (order per chat)

## If you change this

- **Hits:** the literature bot's entities (`../bot/src/lit/model.cppm`); `bench_manager`; `test_manager`; `../../docs/managers.md`
- **Does not hit:** plain collections used without a manager

## Surfaces

| Surface | Role |
|---|---|
| handlers, services | `get`, `update` |

## See

- Source: `src/manager/manager.cppm`, `src/manager/manager.cpp`
