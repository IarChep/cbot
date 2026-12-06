---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: record spaces and SQL tables from types (schema-from-types), TTL by expiry column and a 60 s purge
entity: src/storage/sql_records.cppm
---

# records and SQL tables

Tables of keyed, versioned rows over any SQL provider: records (one text value column) and the
collections' row types (a column per field) share one statement builder; `any_records` is the config
binding of a record space.

## Why this shape

Every statement is built once from the dialect's data; the schema comes from the type (`schema_plan`:
create or check columns). TTL is an expiry column plus a purge: `purge_loop` deletes expired rows every
60 s on shard 0 (several shards share one database). Under virtual time each purge is a real statement:
a test advancing years on SQL storage runs millions of them ([harness](../testing/harness.md)).

## Shape

- `column_def` `src/storage/sql_records.cppm:15`, `table_statements` `:23`, `schema_plan` `:54`, `sql_table` `:103`, `sql_space` `:282`, `sql_records` `:324`, `purge_loop` `:355`
- `any_records` `src/storage/records.cppm:11`

## Connected to

- **owned-by:** [roles](roles.md) (records over SQL)
- **joins:** [sql-engine](sql-engine.md), [collection](collection.md), [provider](provider.md) dialects
- **looks-like-but-is-not:** memory / redis record spaces (TTL natively, no purge)

## If you change this

- **Hits:** schema of every SQL table the library makes (migrations of deployed databases); `test_storage`, `test_postgres`, `test_mysql`
- **Does not hit:** JSON value format ([json](../telegram/json.md))

## Surfaces

| Surface | Role |
|---|---|
| deployed databases | tables `cbot_*` |

## See

- Source: `src/storage/sql_records.cppm`, `src/storage/records.cppm`
