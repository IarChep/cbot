---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: one thread's loop (epoll / IOCP), timers, manual time, offload to the blocking pool
entity: src/core/loop.cppm
---

# event_loop

`cbot::event_loop`: the single-threaded loop every shard runs; timers, posted work, I/O readiness,
the blocking pool behind `offload`, and the manual clock tests drive with `advance`.

## Why this shape

One loop per thread and no locks on the hot path: a chat lives on one shard, so its state is touched by
one thread. Blocking drivers (SQLite, libpq connect, DNS) go to a shared thread pool through `offload`
and resume on the loop that asked. `t_current` is an `extern constinit thread_local` with an inline
accessor so importers inline it (gotchas: P1779).

## Shape

- `event_loop` `src/core/loop.cppm:137`; `loop_handle` (post from other threads, outlives the loop) `:125`
- `blocking_pool` `:95`; `submit_blocking` / `blocking_returned` (the count `advance` waits for)
- manual time: `use_manual_time` `:219`, `advance` `:222` (steps timer by timer; waits in real time
  for offloaded jobs still out: blocking work takes no virtual time), `now()` `:310`
- `spawn` `:313`, `sleep` `:486`, `offload` `:566`, `stopped_as_optional` `:472`
- platform: `src/core/linux/loop_epoll.cpp`, `src/core/win/loop_iocp.cpp`; turn: `src/core/loop.cpp`

## Connected to

- **owns:** timers, the root `task_set`, the posted queue, inboxes from other shards (`spsc_queue`)
- **owned-by:** [shards](shards.md) (one per shard thread), or a test's stack
- **joins:** [task](task.md) (resumes coroutines), [sync](sync.md) (timed waits use its timers)
- **looks-like-but-is-not:** `storage::pool` ([pool](../storage/pool.md)), which pools database connections, not threads

## If you change this

- **Hits:** everything async: every coroutine resumes here; `testing::harness` virtual time
  (`harness_options::virtual_time`) is `use_manual_time` + `advance`; benches in `bench/` (`bench_core`)
- **Does not hit:** [shards](shards.md)' routing of chats (`shard_of`), which only picks a loop

## Surfaces

| Surface | Role |
|---|---|
| [shards](shards.md), `cbot::bot` | run one per thread |
| tests (`test_core*`, harness) | drive manual time |

## See

- Source: `src/core/loop.cppm`, `src/core/loop.cpp`
