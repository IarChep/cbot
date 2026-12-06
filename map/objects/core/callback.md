---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: from_callback, a callback API as an awaitable resumed on the waiter's own loop
entity: src/core/callback.cppm
---

# from_callback

`cbot::from_callback<T>`: wraps a callback-style API as an awaitable; `resume` may be called from any
thread once, the waiter always continues on its own loop.

## Why this shape

Third-party SDKs call back on their own threads. Tokio's oneshot model: the waiter is the receiver,
each copy of `resume_fn` a sender; a second call or a call after the waiter stopped returns false.

## Shape

- `from_callback` `src/core/callback.cppm:143`; `resume_fn<T>` `:116`; shared `callback_state` `:25`

## Connected to

- **joins:** [event-loop](event-loop.md) (`loop_handle` posts the resumption)
- **looks-like-but-is-not:** `offload` ([event-loop](event-loop.md)), which runs *our* blocking code on the pool

## If you change this

- **Hits:** `test_callback`; user services that wrap SDKs (`../../docs/services.md`)
- **Does not hit:** storage providers (they use `offload` or sockets)

## Surfaces

| Surface | Role |
|---|---|
| user services | wrap callback APIs |

## See

- Source: `src/core/callback.cppm`
