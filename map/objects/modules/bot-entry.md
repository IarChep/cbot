---
type: object
cluster: modules
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: cbot::bot<^^roots>, the one entry point; the runtime under it (loop, storage, intake, shards)
entity: src/modules/app.cppm
---

# cbot::bot<^^roots>

The one entry point: `cbot::bot<^^shop> b(load_config(path)); b.provide(x); return b.run();`. The bot is
what the scan finds under the roots: modules, services, entities.

## Why this shape

Explicit steps, checked at compile time; nothing runs until `run()`. Under it, `detail::runtime`
(`src/app/`) does the rest: event loop and Ctrl+C, HTTP/TLS, storage, `getMe`, the command menu,
polling or webhook, and per-shard hooks that make the modules. Every shard makes its own services and
modules in its own thread and stops them before its storage closes.

## Shape

- `bot` `src/modules/app.cppm:21`; `runtime` `src/app/bot.cppm:14` (a `bot_base`); run loop and intake `src/app/bot.cpp` (`route_update` sink `:269`, polling `:283`, webhook `:285`)
- `bot_base` (texts, `api()`, `db()`, `manager<T>()`) in `src/bot/context.cppm`

## Connected to

- **owns:** [shards](../core/shards.md), per-shard [dispatcher](../dispatch/dispatcher.md), [router](../dispatch/router.md), storage, [bot-api](../telegram/bot-api.md)
- **joins:** [config](config.md), [module-scan](module-scan.md), [injection](injection.md), [updates](../telegram/updates.md)
- **looks-like-but-is-not:** the phase 3 `cbot::app` (ghost); [harness](../testing/harness.md) (same steps without the network)

## If you change this

- **Hits:** every bot's `main`; start/stop order; [harness](../testing/harness.md) and [fake-bot](../testing/fake-bot.md) mirror its steps; `test_entry`; `../../docs/entry-point.md`
- **Does not hit:** handler code

## Surfaces

| Surface | Role |
|---|---|
| bot `main` | constructs and runs it |

## See

- Source: `src/modules/app.cppm`, `src/app/bot.cpp`
