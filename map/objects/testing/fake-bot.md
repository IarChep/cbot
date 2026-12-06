---
type: object
cluster: testing
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: testing::fake_bot, a bot without Telegram; feed text and presses, get what it sent; 1 or N shards
entity: src/testing/fake_bot.cppm
---

# fake_bot

`cbot::testing::fake_bot`: a bot without Telegram: feed it text or button presses, get back what it
sent (`sent`: method and JSON). With `threads > 1` updates go through real shards on background threads.

## Why this shape

It takes the runtime's steps with a fake transport ([bot-api](../telegram/bot-api.md)'s `transport`), so
tests run the real dispatcher, router and storage. `CBOT_TEST_THREADS=4` runs a test's `_n4` twin.

## Shape

- `sent` `src/testing/fake_bot.cppm:18`, `fake_bot_options` `:31`, `fake_bot` `:45` (`text`, `press`, `feed_json`, `settle`, `run`, `configure`, `shutdown`); `src/testing/fake_bot.cpp`

## Connected to

- **owns:** [shards](../core/shards.md) (or one loop), a [dispatcher](../dispatch/dispatcher.md) and [router](../dispatch/router.md) per shard, storage roles
- **owned-by:** [harness](harness.md)
- **looks-like-but-is-not:** [bot-entry](../modules/bot-entry.md) (the real runtime: network, Ctrl+C)

## If you change this

- **Hits:** most library tests and the literature bot's tests; keep it in step with `src/app/bot.cpp`
- **Does not hit:** the running bot

## Surfaces

| Surface | Role |
|---|---|
| tests | drive the bot |

## See

- Source: `src/testing/fake_bot.cppm`, `src/testing/fake_bot.cpp`
