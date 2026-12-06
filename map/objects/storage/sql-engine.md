---
type: object
cluster: storage
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: sql_engine per shard and SQL role; short transactions, batches, placeholders; any_sql binding
entity: src/storage/sql.cppm
---

# sql_engine

One per shard and SQL role, over a provider's connections ([pool](pool.md)): short atomic transactions,
batches in two explicit modes (`atomic`, `independent`), statements in the dialect's placeholder style
(`?` becomes `$1...` for a dollar dialect).

## Why this shape

Transactions are short by design: `ask()` inside one is refused (the transaction mark, [task](../core/task.md)),
since waiting for a person would hold a connection and its locks. `any_sql` is the config binding: one
indirect call per user operation.

## Shape

- `sql_tx` `src/storage/sql.cppm:20`, `tx_body` `:27`, `tx_engine` `:34`, `independent_results` `:47`, `sql_engine` `:50`, `any_sql` `:219`
- coroutine bodies of non-template code in `src/storage/sql.cpp` (gotchas)

## Connected to

- **owns:** a [pool](pool.md)
- **owned-by:** [roles](roles.md)
- **joins:** [database](database.md) (`exec`, `one`, `tx`), [records](records.md) (tables over SQL)

## If you change this

- **Hits:** [database](database.md), [records](records.md), [collection](collection.md) on SQL roles; `test_database`, `test_storage`
- **Does not hit:** records-only providers (memory, redis)

## Surfaces

| Surface | Role |
|---|---|
| handlers | `c.db().exec(...)`, `tx` |

## See

- Source: `src/storage/sql.cppm`, `src/storage/sql.cpp`
