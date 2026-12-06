---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: storage::pool, connections per shard and role; FIFO wait with busy timeout; reset/replace; retry rule
entity: src/storage/pool.cppm
---

# storage::pool

The connection pool every SQL provider's connections go through: one per shard and role, lazy connects,
FIFO waiting with a time limit, a connection stopped half-way is reset before its next statement, one that
lost its exchange is replaced; and the retry rule.

## Why this shape

An idle connection is leased without a frame. Waiting is a [sync](../core/sync.md) `semaphore` with
`busy_timeout` (30 s): "database busy ... every connection is leased (a transaction still open? inside
db.tx use the `tx` argument)". `with_retry` repeats once on `unavailable` (never performed) or, for
idempotent work, `unknown_outcome`.

## Shape

- `pool` `src/storage/pool.cppm:18`, `lease` (`begin`/`end`/`failed`, `run`), `acquire`, `acquire_waiting` (the busy error), `give_back`; `with_retry`

## Connected to

- **owned-by:** [sql-engine](sql-engine.md)
- **joins:** [sync](../core/sync.md) (`semaphore`), [error-and-log](../core/error-and-log.md) (`storage_errc`)
- **looks-like-but-is-not:** `blocking_pool` ([event-loop](../core/event-loop.md)), threads for `offload`

## If you change this

- **Hits:** every SQL statement; transactions (`tx` holds a lease); `test_storage_core`, `bench_storage`
- **Does not hit:** memory and redis record spaces (no pool)

## Surfaces

| Surface | Role |
|---|---|
| operators | see "database busy" in the log |

## See

- Source: `src/storage/pool.cppm`
