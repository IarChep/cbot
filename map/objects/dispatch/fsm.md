---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: c.state(), a stored per-(chat, user) state and data; state rules route by it
entity: src/bot/context.cppm
---

# fsm

`c.state()`: a stored (chat, user) state, an enum value plus optional data; `[[=cbot::on::state(E::x)]]`
rules take updates first while it is set.

## Why this shape

For flows that must survive restarts or span handlers (unlike [dialog](dialog.md)). Stored in the
`fsm` collection with a TTL of `dialog_timeout`; loaded once per update.

## Shape

- `fsm` `src/bot/context.cppm:252`: `set` `:255`/`:257`, `is` `:259`, `current` `:260`, `data` `:263`; `fsm_record` `:28`
- `state_t` / `state()` annotation `src/modules/annotations.cppm:82`, `:87`

## Connected to

- **joins:** [router](router.md) (state rules first; `/cancel` beats them), `bot_data::fsm` ([collection](../storage/collection.md))
- **looks-like-but-is-not:** [dialog](dialog.md) (`ask()`, in memory, lost on restart)

## If you change this

- **Hits:** the `fsm` collection's stored format (existing rows); state routing; `test_routing`
- **Does not hit:** `ask()` dialogs

## Surfaces

| Surface | Role |
|---|---|
| handlers | set / read state |

## See

- Source: `src/bot/context.cppm`, `src/bot/context.cpp`
