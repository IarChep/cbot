---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: [../objects/dispatch/jobs.md, ../objects/storage/collection.md]
produces: [../objects/modules/injection.md]
description: a stored job comes due and runs its on::job handler once
---

# job-fire

A job scheduled with `c.jobs().at/after(...)` is stored, armed as a timer, and at its time runs the
`[[=cbot::on::job]]` handler for its payload type, then its record goes.

## Input → Movement → Output

Input: a payload struct and a time. Movement: refuse an unhandled type, store, pick the shard, sleep,
re-read the record, call the handler. Output: the handler's effects; the record removed.

## Why this shape

Stored first, so a restart keeps it (`resume_stored` re-arms all); re-read at fire time, so `cancel`
is just deleting the record; no retries, so a failing handler cannot loop.

## Steps

1. `jobs_t::at` refuses a type without a handler (`src/bot/jobs.cppm:52-56`), stores a `job_record`, arms on `shard_of(shard_key)` or this shard.
2. `fire` (`src/bot/jobs.cpp:114`): `sleep` until `run_at`, `store_->get(id)` (gone = cancelled), call the handler (`run_module_job`, `src/modules/inject.cppm:233`), log a throw, remove the record.
3. At start: `resume_stored` (`src/bot/jobs.cpp:101`) re-arms every stored job; overdue ones run at once.

## If you change this

- **Hits:** the literature bot's collection deadlines; `test_jobs`
- **Does not hit:** services' `run()` loops

## Surfaces

| Surface | Role |
|---|---|
| handlers | schedule |

## See

- Source: `src/bot/jobs.cpp`
