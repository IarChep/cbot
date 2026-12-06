---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: [../objects/modules/config.md, ../objects/modules/bot-entry.md]
produces: [../objects/core/shards.md, ../objects/storage/roles.md, ../objects/modules/injection.md, ../objects/dispatch/jobs.md]
description: cbot::bot::run(), storage, getMe, modules, jobs, intake per shard; the reverse on stop
---

# start-stop

`cbot::bot::run()` starts the shards; each opens its storage, makes its services and modules, then the
bot takes updates; on Ctrl+C the same in reverse. The full order is in `../../docs/entry-point.md`.

## Input → Movement → Output

Input: a checked `cbot::config` and the compile-time tables. Movement: per shard, storage, the
library's collections, getMe (shard 0), modules, command menu, stored jobs and interrupted dialogs,
intake. Output: a running bot; at stop, closed storage with managers flushed.

## Why this shape

Nothing takes an update before every module started; nothing stops before intake is joined; managers
close last (write-behind's last flush) before storage closes.

## Steps

1. `runtime::run` (`src/app/bot.cpp:79`) starts `shards` (`:100`); each shard runs `serve_shard` (`:179`).
2. Storage: `shard_storage::open` every role (`:200`), `open_bot_data` (`:203`); shard 0 `get_me` (`:213`).
3. `hooks_.start` makes and starts services and modules (`:235`, [injection](../objects/modules/injection.md)); `publish_commands` (`:240`).
4. `jobs->resume_stored()` (`:263`), `report_interrupted_dialogs()` (`:264`); intake spawned: polling (`:283`) or webhook (`:286`).
5. Stop: intake joined (`:291-292`), dispatcher closed with grace (`:298`), jobs closed, modules stopped (`hooks_.stop`), managers closed (`:305`), storage last.

## If you change this

- **Hits:** every bot's lifetime; [harness](../objects/testing/harness.md) and [fake-bot](../objects/testing/fake-bot.md) mirror it; `test_entry`, `test_bot`
- **Does not hit:** handler code

## Surfaces

| Surface | Role |
|---|---|
| operators | start, Ctrl+C |

## See

- Source: `src/app/bot.cpp`; `../../docs/entry-point.md`
