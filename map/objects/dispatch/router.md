---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: detail::router, which module rule takes an update; middleware chain; error reports
entity: src/bot/router.cppm
---

# detail::router

`cbot::detail::router` (internal, one per shard): picks the module rule for an update and runs the
modules' middleware around it.

## Why this shape

Rule order: the current FSM state's rules, then commands (modules', then the library's own: cancel,
help), then typed buttons by the type id in their data (one lookup), then the other rules in order.
Tables are static, built at compile time ([module-tables](../modules/module-tables.md)): no virtual
calls, no type erasure on the path. Failures go to `on::error(everywhere)` or the log, never out.

## Shape

- `module_rules` `src/bot/router.cppm:26`, `next` `:71`, `router` `:108`
- `route` `src/bot/router.cpp:155` (the order above), `dispatch` `:126`/`:130`, `has_command` `:113`,
  `report_interrupted` `:243`, `report_failure` `:234`; stale stored buttons answer `cbot.button_stale`

## Connected to

- **owned-by:** [bot-entry](../modules/bot-entry.md), [fake-bot](../testing/fake-bot.md)
- **joins:** [module-tables](../modules/module-tables.md) (the rules), [fsm](fsm.md) (state rules), [button-codec](../buttons/button-codec.md) (`peek_tag`), [dispatcher](dispatcher.md)
- **looks-like-but-is-not:** the phase 3 public router (a ghost, removed in 5a)

## If you change this

- **Hits:** which handler runs for every update; `/help` and `setMyCommands`; `test_routing`, `test_modules`, `test_handler`
- **Does not hit:** whether an update answers a parked `ask()` ([dispatcher](dispatcher.md))

## Surfaces

| Surface | Role |
|---|---|
| modules | their rules are selected here |

## See

- Source: `src/bot/router.cpp`
