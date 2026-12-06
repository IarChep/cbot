---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: cbot::context, what a handler gets; reply/edit/answer, ask, tr, data, state, db, managers, jobs
entity: src/bot/context.cppm
---

# context

`cbot::context`: everything a handler reaches for one update: the update, replies, `ask()`, texts,
per-user/chat data, FSM state, storage, managers, jobs. `job_context` is the chat-less version for jobs.

## Why this shape

A context is a view over the shard's `services` (api, storage, managers, jobs) plus the update; a
dialog's updates are kept in a deque so references taken before `ask()` stay valid. `plain()` escapes
the library's own texts for the bot's `parse_mode`.

## Shape

- `services` (per-shard bundle) and `bot_data` (the library's collections: fsm, user/chat data, buttons, jobs, dialogs) in `src/bot/context.cppm`
- `job_context` `:214`, `fsm` `:252`, `context` `:283`; `reply` `:352`, `ask` `:392`, `choose` `:394`, `plain` `:398`, `user_data` `:421`
- `dialog_hooks`, `dialog_cancelled`, `dialog_mark`, `interrupted_dialog`: see [dialog](dialog.md)

## Connected to

- **owns:** nothing durable; reads `services`
- **joins:** [bot-api](../telegram/bot-api.md), [database](../storage/database.md), [collection](../storage/collection.md), [manager](../managers/manager.md), [jobs](jobs.md), [i18n](i18n.md), [keyboard](../telegram/keyboard.md)
- **looks-like-but-is-not:** `job_context` (no chat, no user, no `ask`)

## If you change this

- **Hits:** C++ module interface imported by most of `src/bot`, `src/modules`, `src/testing`: a
  near-full rebuild; every handler's API (`../../docs/entry-point.md`); the literature bot `../bot/`
- **Does not hit:** routing order ([router](router.md))

## Surfaces

| Surface | Role |
|---|---|
| every handler | its one parameter |

## See

- Source: `src/bot/context.cppm`, `src/bot/context.cpp`
