---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: collection<K, T>, every stored thing is a named typed collection in a role; rows or JSON; overridable
entity: src/storage/collection.cppm
---

# collection

`storage::collection<K, T>`: everything stored, the library's data and the user's, is a named typed
collection K -> T in a role. A row type (an aggregate of scalars) on SQL gets a column per field;
anything else is JSON in a record space.

## Why this shape

One model for fsm, user/chat data, buttons, jobs, dialog marks and entities. The table or key prefix
comes from config (`"collections"`), then `[[=cbot::table]]`, then `cbot_<name>`; TTL per collection; a
user type marked `[[=cbot::collection_impl("name")]]` replaces the library's for that name.

## Shape

- key concepts `src/storage/collection.cppm:24`, `:26`; `row_type` `:100`; `collection_impl_type` `:219`; `collection` `:269`; `collections` `:480`
- the library's: `bot_data` / `open_bot_data` in `src/bot/context.cppm`

## Connected to

- **owned-by:** `collections` per shard
- **joins:** [records](records.md) (tables / spaces), [json](../telegram/json.md), [config](../modules/config.md) (`collection_config`), [manager](../managers/manager.md)
- **looks-like-but-is-not:** an entity ([entity-policy](../managers/entity-policy.md)): an entity's collection has one owner shard per key and a cache

## If you change this

- **Hits:** stored data's layout (existing tables and rows must still read); `test_collection`; `tools/migrate_cbot_kv.sql` (leftover)
- **Does not hit:** raw `c.db().exec` SQL

## Surfaces

| Surface | Role |
|---|---|
| the library | fsm, data, buttons, jobs, dialogs |
| bot authors | entities, own collections |

## See

- Source: `src/storage/collection.cppm`, `src/storage/collection.cpp`
