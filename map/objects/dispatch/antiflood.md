---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: built-in antiflood module, a token bucket per user on shard_of(user)
entity: src/bot/antiflood.cppm
---

# antiflood

`cbot::antiflood`: a built-in bot module added as a root (`cbot::bot<^^demo, ^^cbot::antiflood>`); a token
bucket per user, excess updates dropped.

## Why this shape

One bucket per user for the whole bot, living on `shard_of(user id)` in the `flood_buckets` service; a
check from another shard is one `on_shard` round trip. It is an ordinary module: the library eats its own
module API.

## Shape

- `flood_buckets` service `src/bot/antiflood.cppm:19`, module `antiflood` `:35`; config `"modules": {"antiflood": {"rate", "burst"}}`

## Connected to

- **joins:** [injection](../modules/injection.md) (`remote<S>`), [shards](../core/shards.md), [router](router.md) middleware
- **looks-like-but-is-not:** [bot-api](../telegram/bot-api.md) rate limits (outgoing, not incoming)

## If you change this

- **Hits:** bots that add it as a root; `test_antiflood`
- **Does not hit:** bots without it

## Surfaces

| Surface | Role |
|---|---|
| bot authors | add as a root |

## See

- Source: `src/bot/antiflood.cppm`, `src/bot/antiflood.cpp`
