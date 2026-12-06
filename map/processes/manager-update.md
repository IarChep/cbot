---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: [../objects/managers/manager.md, ../objects/managers/entity-policy.md]
produces: [../objects/storage/collection.md, ../objects/managers/sieve-cache.md]
description: manager<T>::update(k, f), owner shard, turn per key, change a copy, store, then cache
---

# manager-update

`users.update(id, f)`: on the key's owner shard, in the key's turn, `f` changes a copy; the storage
gets it, then the cache.

## Input → Movement → Output

Input: a key and a function. Movement: refuse inside a transaction, go to the owner shard, take the
turn, load on a miss, run `f` on a copy (with `turn_timeout`), write (optimistic version, retried on
conflict) or queue for write-behind. Output: the stored entity and the cache entry.

## Why this shape

A throw or a failed write changes neither storage nor cache; turns serialize one entity, not the shard.

## Steps

1. `update` (`src/manager/manager.cppm:159`): `inside_transaction` refuses (`:163`), `mark_transaction` (`:167`); another owner: `update_remote` (`:169`).
2. `lock_turn` (`:173`); a miss or expired entry: `load` (`:175`).
3. `f(copy)` under `policy.turn_timeout` (`:187`); write-behind: `finish_put` (`:191`) then `apply_put`; else `commit` (`:195`), on a version conflict `refresh` (`:196`) and again.

## If you change this

- **Hits:** every entity write; `bench_manager` (`mgr_update`); `test_manager`
- **Does not hit:** `get()` (no turn)

## Surfaces

| Surface | Role |
|---|---|
| handlers, services | update entities |

## See

- Source: `src/manager/manager.cppm`
