---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: ask()/choose() dialogs, parked sessions, cancellation rules, marks for interrupted dialogs
entity: src/bot/context.cppm
---

# dialog (ask)

`c.ask<T>(question)`: the handler waits for the (chat, user)'s next update as its answer; T is text, a
number, `tg::message` or a button data struct.

## Why this shape

A wrong answer gets a retry and the question stays open. `/cancel`, another registered command, a press
of a button that is not a T, or `dialog_timeout` throw `dialog_cancelled` into the handler (not an error:
uncaught it just ends the handler); the command or press then runs as a new update. `ask()` inside a
transaction is refused at once (it would hold a connection for minutes). A dialog leaves a mark in
storage from its first `ask()`; a mark left by a stop is reported at the next start
(`on_dialog_interrupted`): a dialog does not survive a restart.

## Shape

- `ask` template `src/bot/context.cppm` (`task<T> context::ask`), `answer_of<T>`, `detail::takes_press<T>`
- `dialog_hooks` (`next_update(takes_press)`), `dialog_cancelled` `:108`, `handler_timeout` `:119`, `dialog_mark` `:93`, `interrupted_dialog` `:100`
- the waiting side: [dispatcher](dispatcher.md) sessions

## Connected to

- **owned-by:** [dispatcher](dispatcher.md) sessions
- **joins:** [context](handler-context.md), `bot_data::dialogs` ([collection](../storage/collection.md)), [router](router.md) `report_interrupted`
- **looks-like-but-is-not:** [fsm](fsm.md), a stored state that state rules route by and that survives restarts

## If you change this

- **Hits:** [dispatcher](dispatcher.md) `handle`/`answer`; the literature bot's dialogs (`../bot/src/lit/`); `test_dialog`
- **Does not hit:** FSM state rules ([fsm](fsm.md))

## Surfaces

| Surface | Role |
|---|---|
| handlers | `ask`, `choose` |
| users | answer, `/cancel` |

## See

- Source: `src/bot/context.cppm`, `src/bot/dispatcher.cpp`
