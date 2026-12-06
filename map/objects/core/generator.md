---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: async_generator, coroutines that co_await between co_yields (daily ticks)
entity: src/core/gen.cppm
---

# async_generator

`cbot::async_generator<T>`: a coroutine that `co_await`s between its `co_yield`s.

## Why this shape

Some sources produce values over time (a tick each day); a generator keeps the consumer's loop simple
and stoppable (spec phase 4, part A).

## Shape

- `async_generator` `src/core/gen.cppm:13`; body in `src/core/gen.cpp`

## Connected to

- **joins:** [jobs](../dispatch/jobs.md): `daily(time)` yields a tick per day (`src/bot/jobs.cppm:23`)
- **looks-like-but-is-not:** [task](task.md) (one value), [sync](sync.md) `channel` (between two coroutines)

## If you change this

- **Hits:** `test_gen`; `daily()` in [jobs](../dispatch/jobs.md)
- **Does not hit:** handlers

## Surfaces

| Surface | Role |
|---|---|
| `cbot::daily` users | a tick per day |

## See

- Source: `src/core/gen.cppm`
