---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: one chat's updates strictly in order, chats in parallel; dedup of repeated update ids
entity: src/bot/queue.cppm
---

# update_queue and update_dedup

`cbot::update_queue`: one chat's updates strictly in order (FSM steps never race), different chats in
parallel; keyless jobs run at once. `update_dedup`: drops a repeated `update_id` (webhook retries,
polling restarts).

## Why this shape

Order per chat is what a dialog needs; parallelism across chats is what throughput needs. A parked
dialog is not in flight, so the chat's queue moves on and the next update can answer it.

## Shape

- `update_queue` `src/bot/queue.cppm:10`; key: `update_queue::key_of(u)`
- `update_dedup` `src/bot/dedup.cppm:9` (a ring of the last 4096 ids); used by `src/app/bot.cpp` and `src/testing/fake_bot.cpp`

## Connected to

- **owned-by:** [dispatcher](dispatcher.md)
- **looks-like-but-is-not:** [manager](../managers/manager.md) turns (order per entity key, not per chat)

## If you change this

- **Hits:** ordering guarantees of every handler; `test_queue`; shard choice uses the same key (`route_update`)
- **Does not hit:** jobs scheduling ([jobs](jobs.md))

## Surfaces

| Surface | Role |
|---|---|
| dispatcher | pushes every update |

## See

- Source: `src/bot/queue.cppm`, `src/bot/queue.cpp`, `src/bot/dedup.cppm`
