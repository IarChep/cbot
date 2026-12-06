---
type: object
cluster: testing
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: testing::harness<^^ns>, a bench for a bot's modules on fake_bot; users, buttons by text, virtual time
entity: src/testing/harness.cppm
---

# harness

`cbot::testing::harness<^^ns>`: a bench for a bot's modules, on [fake-bot](fake-bot.md): `t.user(1).send(...)`,
`press(T{...})` or `press("text")`, `t.replied(...)`, `t.advance(10min)`.

## Why this shape

The same steps as `cbot::bot` (entities, then modules per shard, [injection](../modules/injection.md),
then stored jobs resumed on shard 0) without the network; dialogs a previous run left are reported only
when a test calls `fake_bot::interrupted_dialogs()`, so it can read the replies. Virtual time (`virtual_time`, one thread) is the loop's manual clock: `advance` runs
timer by timer and waits for blocking work (a SQLite statement) in real time, since it takes no virtual
time. On SQL storage the 60 s purge ([records](../storage/records.md)) makes years of virtual time
millions of statements: advance days, not years.

## Shape

- `harness_options` `src/testing/harness.cppm:20` (`storage`, `virtual_time`, `dialog_timeout`, `modules_json`, `services_json`), `harness` `:34` (its constructor resumes stored jobs, as `src/app/bot.cpp:263`), `advance` (calls `event_loop::advance`)

## Connected to

- **owns:** a [fake-bot](fake-bot.md), the shards' `shard_set`s
- **joins:** [event-loop](../core/event-loop.md) (manual time), [button-codec](../buttons/button-codec.md) (`press`)

## If you change this

- **Hits:** the literature bot's `bot/tests/test_lit.cpp`; library tests on modules (`test_dialog`, `test_jobs`, ...)
- **Does not hit:** the running bot

## Surfaces

| Surface | Role |
|---|---|
| bot authors' tests | drive modules |

## See

- Source: `src/testing/harness.cppm`
