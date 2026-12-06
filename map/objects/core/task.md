---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: task<T> coroutine, stop tokens, cancellation as P2300 "stopped" (not an exception)
entity: src/core/task.cppm
---

# task

`cbot::task<T>`: the lazy coroutine every async function returns, with its stop token chain.

## Why this shape

Cancellation is a signal, not an exception: a stopped coroutine is never resumed; the stop goes up to
the nearest interception point (`stopped_as_optional`, a scope's child, `loop.run`, `shards::run`) and
the frames between are destroyed (P2300 `set_stopped`, P3552). Only the synchronous boundaries throw
`cancelled`. Measured to be no slower than Tokio in any row (plan core-stopped-speed).

## Shape

- `task` `src/core/task.cppm:196`; `promise_base` `:140`
- `stop_source` `:55`, `stop_token` `:38`, `stop_callback` `:90`; `cancelled` `:17`
- transaction marks for `ask()` refusal: `in_transaction_awaiter` `:363`, `mark_transaction_awaiter` `:375`
- `live_frames()` counts frames in debug presets (`CBOT_COUNT_FRAMES`)

## Connected to

- **owned-by:** [scope](scope.md) children, the loop's root set ([event-loop](event-loop.md))
- **joins:** [sync](sync.md) awaiters read the stop token; [dialog](../dispatch/dialog.md) refuses `ask()` inside a transaction mark
- **looks-like-but-is-not:** [generator](generator.md) (`async_generator`, which yields many values)

## If you change this

- **Hits:** every coroutine in the library; the GCC 16 traps in `../../docs/dev/gotchas.md` (coroutine
  bodies in `.cpp`, braced temporaries, `co_await` in `&&`); `test_stopped`, `test_conformance`
- **Does not hit:** the loop's scheduling order ([event-loop](event-loop.md))

## Surfaces

| Surface | Role |
|---|---|
| every handler, service, provider | returns `task<>` |

## See

- Source: `src/core/task.cppm`, `src/core/task.cpp`
