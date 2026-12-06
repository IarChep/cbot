---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: jobs_t, persistent one-shot jobs per shard (after/at/cancel) and daily ticks
entity: src/bot/jobs.cppm
---

# jobs_t

`cbot::jobs_t`: each shard's scheduler of persistent one-shot jobs: `after(delay, payload)`,
`at(time, payload)`, `cancel(id)`; the payload's type picks the `[[=cbot::on::job]]` handler.

## Why this shape

Jobs are stored (collection `jobs`) and reloaded at start, so a deadline outlives the bot. A job runs on
`shard_of` its `[[=cbot::shard_key]]` field, else on the shard that scheduled it. No retries: a handler
that throws is logged and its record removed. Repeating work belongs to a service's `run()` (`every()`,
`daily()`). A job type with no handler is refused when scheduled (`at` throws), not lost when due.

## Shape

- `job_record` `src/bot/jobs.cppm:12`, `job_store` `:17`, `daily` `:23`, `jobs_t` `:36`, `after` `:44`
- handler call: `run_module_job` `src/modules/inject.cppm:233`; registration `modules::register_module_jobs`

## Connected to

- **owned-by:** `services::jobs` per shard ([context](handler-context.md))
- **joins:** [shards](../core/shards.md) (`shard_key`), [collection](../storage/collection.md), [generator](../core/generator.md) (`daily`), [event-loop](../core/event-loop.md) timers
- **looks-like-but-is-not:** a service's `run()` loop ([injection](../modules/injection.md))

## If you change this

- **Hits:** stored `jobs` rows (format must keep parsing); the literature bot's deadlines; `test_jobs`
- **Does not hit:** update routing

## Surfaces

| Surface | Role |
|---|---|
| handlers, jobs | `c.jobs()` |

## See

- Source: `src/bot/jobs.cppm`, `src/bot/jobs.cpp`
