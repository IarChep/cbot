---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: [../objects/telegram/updates.md, ../objects/dispatch/dispatcher.md, ../objects/dispatch/update-queue.md, ../objects/dispatch/router.md, ../objects/modules/module-tables.md]
produces: [../objects/telegram/bot-api.md]
description: an update from Telegram to a handler and back
---

# update-turn

An update leaves Telegram, reaches its chat's shard, waits its turn in the chat's queue, is matched to one
module rule and runs that handler in its own session.

## Input → Movement → Output

Input: a `tg::update` plus its raw JSON from polling or the webhook. Movement: dedup, shard by chat, queue
per chat, dispatcher (parked dialog or new session), router (middleware, rule order), the handler.
Output: the handler's Bot API calls (replies, edits, answers).

## Why this shape

Per-chat order with no locks (one shard owns a chat); static rule tables with direct calls; a handler's
own scope so its time limit and failure stay its own.

## Steps

1. Intake: `run_polling` / `webhook_receiver` call the sink (`src/app/bot.cpp:269`), which drops repeats (`update_dedup`) and calls `route_update`.
2. `route_update` picks `shard_of(chat)` and sends it there (`src/bot/dispatcher.cpp:131`); `dispatcher::push` queues it under the chat key (`:148`).
3. `dispatcher::handle` (`:192`): a parked `ask()` of that (chat, user) gets it ([dialog](dialog.md)), else `start` (`:214`) makes a session.
4. `run_session` (`:156`): a scope with the handler's time limit, then `router::dispatch` (`src/bot/router.cpp:130`): module middleware, then `route` (`:155`): state rules, commands, typed buttons, other rules.
5. The rule's generated call runs the method ([module-tables](../objects/modules/module-tables.md)); a returned string is sent; an unanswered button press is answered; a failure goes to `on::error` or the log.

## If you change this

- **Hits:** every handler's ordering and isolation; `test_handler`, `test_routing`, `test_dialog`, `bench_dispatch`
- **Does not hit:** jobs (no update: [job-fire](job-fire.md))

## Surfaces

| Surface | Role |
|---|---|
| Telegram users | send, press |

## See

- Objects: [dispatcher](../objects/dispatch/dispatcher.md), [router](../objects/dispatch/router.md), [handler-context](../objects/dispatch/handler-context.md)
- Source: `src/bot/dispatcher.cpp`, `src/bot/router.cpp`
