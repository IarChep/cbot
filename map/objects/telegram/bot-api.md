---
type: object
cluster: telegram
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: tg::api, the Bot API client per shard; outgoing rate limits; replaceable transport
entity: src/tg/api_core.cppm
---

# tg::api

`cbot::tg::api`: the Bot API client, one per shard: typed calls (`api.send_message(...)`), outgoing
rate limits, uploads.

## Why this shape

Short typed calls are compiled once in the library; the generic `api(params)` instantiates JSON code in
the caller and costs minutes of compile time there. The per-chat limits live in each shard's api (a chat
is pinned to one shard); the global ~30/s limit is one atomic slot shared by all shards (`global_rate`).
The `transport` is a function so tests swap in a fake.

## Shape

- `transport` `src/tg/api_core.cppm:15`, `global_rate` `:42`, `rate_limits` `:66`, `api` `:80`
- generated methods: `src/tg/gen/api_methods.cppm`; `sent_message` `src/tg/sent_message.cppm:12`

## Connected to

- **owns:** an [http](../transport/http.md) client (through `transport`)
- **owned-by:** `services::api` per shard ([context](../dispatch/handler-context.md)), [bot-entry](../modules/bot-entry.md)
- **joins:** [bot-api-types](bot-api-types.md), [keyboard](keyboard.md), [input-file](input-file.md), [json](json.md)
- **looks-like-but-is-not:** [context](../dispatch/handler-context.md) `reply`/`edit`, the handler-side helpers over it

## If you change this

- **Hits:** every send; [fake-bot](../testing/fake-bot.md) records through `transport`; `test_tg_*`, `test_bot_api`
- **Does not hit:** incoming updates ([updates](updates.md))

## Surfaces

| Surface | Role |
|---|---|
| handlers | `c.api()` |
| Telegram | receives the calls |

## See

- Source: `src/tg/api_core.cppm`, `src/tg/api.cpp`
