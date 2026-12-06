---
type: object
cluster: telegram
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: where updates come from, long polling (run_polling) or a webhook receiver
entity: src/tg/updates.cppm
---

# update sources

`run_polling` (getUpdates loop) and `webhook_receiver` (an [http](../transport/http.md) server): both
hand each update, typed plus its raw JSON, to a sink.

## Why this shape

The sink decides how to run the handling (the bot routes it to its chat's shard); exceptions in the
sink are logged and swallowed so one bad update does not stop intake.

## Shape

- `polling_options` `src/tg/updates.cppm:14`, `run_polling` `:22`, `webhook_config` `:24`, `webhook_receiver` `:33`

## Connected to

- **joins:** [bot-entry](../modules/bot-entry.md) (picks one from config), [dispatcher](../dispatch/dispatcher.md) (`route_update` is the sink)
- **looks-like-but-is-not:** [fake-bot](../testing/fake-bot.md) `text()` / `press()`, which push updates directly

## If you change this

- **Hits:** intake of the running bot; `test_tg_updates`
- **Does not hit:** tests on the harness (no polling)

## Surfaces

| Surface | Role |
|---|---|
| Telegram | delivers updates |

## See

- Source: `src/tg/updates.cppm`, `src/tg/updates.cpp`
