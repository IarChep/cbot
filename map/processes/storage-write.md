---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: [../objects/storage/collection.md, ../objects/storage/records.md, ../objects/storage/sql-engine.md, ../objects/storage/pool.md]
produces: [../objects/storage/provider.md]
description: a collection write down to the provider, records or rows, engine, pool lease, connection
---

# storage-write

`collection.put(k, v)` turns into one statement (or a record-space call) on a leased connection of the
role's provider.

## Input → Movement → Output

Input: a key and a typed value. Movement: the collection's binding (rows or JSON record), the table's
prebuilt statement, the shard's SQL engine, a pool lease (wait up to `busy_timeout`), the provider's
connection (a socket, or `offload` for SQLite). Output: the stored row and its version.

## Why this shape

Statements are built once from the dialect; a memory hit or a record-space call needs no frame (`op<R>`);
retry once only where it is safe (`with_retry`).

## Steps

1. `collection::put` (`src/storage/collection.cppm:295`), or a user's `collection_impl` (`:237`).
2. Row types: `sql_table` (`src/storage/sql_records.cppm:103`); JSON: a record space (`any_records`, `src/storage/records.cppm:11`; `sql_records` `src/storage/sql_records.cppm:324` on SQL).
3. `sql_engine` runs the statement (`src/storage/sql.cppm:50`) through `with_retry` / `pool::acquire` (`src/storage/pool.cppm`).
4. The provider's connection executes it (`src/storage/providers/*.cpp`; SQLite via `offload`).

## If you change this

- **Hits:** every write the library and bots make; `bench_storage`; `test_storage*`
- **Does not hit:** the manager's cache policy

## Surfaces

| Surface | Role |
|---|---|
| deployed databases | receive writes |

## See

- Source: `src/storage/`
