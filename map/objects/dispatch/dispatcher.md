---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: per-shard dispatcher, updates to handler sessions; parks dialogs; routes to a chat's shard
entity: src/bot/dispatcher.cppm
---

# dispatcher

`cbot::dispatcher`: one per shard; turns incoming updates into handler runs (sessions), one chat in
order, chats in parallel; parks a session waiting in `ask()` under its (chat, user).

## Why this shape

A handler that asks is a suspended coroutine, not a state machine: the next update of that (chat,
user) resumes it. A registered command or a press that this `ask<T>` cannot take (another type) ends the
dialog and runs as a new update, so its own handler may ask in turn. `/cancel` ends it with a reply.

## Shape

- `dispatcher` `src/bot/dispatcher.cppm:15`; `route_update` `src/bot/dispatcher.cpp:131` (to the chat's shard)
- `handle` `:192` (to a parked session or a new one), `start` `:214`, `answer` `:222`, `run_session` `:156`
  (handler scope + time limit), `cancel`, `report_interrupted_dialogs` `:244` (marks left by a stop)
- `session` (a `dialog_hooks`) in `dispatcher.cpp`; `waiters_` map (chat, user) -> session

## Connected to

- **owns:** an [update-queue](update-queue.md), sessions ([dialog](dialog.md))
- **joins:** [router](router.md) (`dispatch`, `route`, `has_command`), [context](handler-context.md), [scope](../core/scope.md), [shards](../core/shards.md)
- **looks-like-but-is-not:** [router](router.md), which picks the rule; the dispatcher decides *whether* an update is an answer

## If you change this

- **Hits:** every update's path; dialogs, handler time limits, dialog marks; [fake-bot](../testing/fake-bot.md)
  and [bot-entry](../modules/bot-entry.md) construct it; `test_dialog`, `test_handler`, `test_bot`
- **Does not hit:** rule order inside the router ([router](router.md))

## Surfaces

| Surface | Role |
|---|---|
| update sources | `route_update` |
| handlers | live in its sessions |

## See

- Source: `src/bot/dispatcher.cpp`
