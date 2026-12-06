---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: event, async_mutex, semaphore, channel; one loop only, FIFO, cancellable waits
entity: src/core/sync.cppm
---

# sync

Coroutine synchronisation on one loop: `event`, `async_mutex`, `semaphore`, `channel`.

## Why this shape

Awaiters, not coroutines: a wait costs no frame. Waits are FIFO and cancellable; a timed wait
(`acquire_for`, `lock_for`, `event::wait(ms)`) removes its waiter on timeout, so a later release never
hands a unit to a dead waiter. Same-loop only: across shards use [shards](shards.md)' messages.

## Shape

- `event` `src/core/sync.cppm:55`; shared waiter logic `grant_awaiter` `:139`, `try_grant_awaiter` `:216`
- `async_mutex` `:228`, `semaphore` `:277`, `channel<T>` `:379` (bounded, Go-like, `close()`)

## Connected to

- **joins:** [event-loop](event-loop.md) timers (timed waits), [task](task.md) stop tokens
- **owned-by:** users: `storage::pool` holds a `semaphore` of idle connections ([pool](../storage/pool.md)); the dispatcher's sessions use `event`

## If you change this

- **Hits:** [pool](../storage/pool.md) (busy timeout), [dispatcher](../dispatch/dispatcher.md) (sessions park on `event`), [manager](../managers/manager.md) turns; `test_sync`
- **Does not hit:** [shared values across shards](shards.md) (`cbot::shared`, a real mutex)

## Surfaces

| Surface | Role |
|---|---|
| library internals, user code | wait / signal |

## See

- Source: `src/core/sync.cppm`
