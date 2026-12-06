---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: structured concurrency, a scope owns spawned tasks and waits for all; timeouts
entity: src/core/scope.cppm
---

# scope

`cbot::scope`: structured concurrency; a scope owns the tasks spawned into it, hands them its stop
token and waits for all of them.

## Why this shape

No task outlives its owner: the first failure stops the rest (`errors::propagate`) or is logged
(`errors::log`). A handler runs in its own scope so its time limit stops it alone (dispatcher).

## Shape

- `scope` `src/core/scope.cppm:13`; `scope::run` (the body + its children); `timeout_error` `:97`
- children are cancelled and destroyed in `~scope` if not joined (logged)

## Connected to

- **owns:** child [task](task.md)s
- **joins:** [dispatcher](../dispatch/dispatcher.md) (a handler's scope and its time limit), [shards](shards.md) (drain on stop)
- **looks-like-but-is-not:** the loop's root `task_set` ([event-loop](event-loop.md)), which is fire-and-forget

## If you change this

- **Hits:** handler time limits (`services::handler_timeout`), bot stop order, `test_scope`
- **Does not hit:** [sync](sync.md) primitives

## Surfaces

| Surface | Role |
|---|---|
| dispatcher, `cbot::bot` stop, user code | spawn and join |

## See

- Source: `src/core/scope.cppm`, `src/core/scope.cpp`
