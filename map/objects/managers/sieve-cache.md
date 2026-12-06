---
type: object
cluster: managers
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: SIEVE eviction (NSDI'24) with pinning, the manager's cache
entity: src/manager/sieve.cppm
---

# sieve_cache

The SIEVE eviction algorithm (Zhang et al., "SIEVE is Simpler than LRU", NSDI'24; reference libCacheSim
`Sieve.c`) with pinning: a FIFO queue, a hit sets `visited` and moves nothing, the hand evicts the first
unvisited entry.

## Why this shape

A hit is one flag write (no list splice as in LRU), which keeps `get()` cheap; pinned entries (in a turn)
are skipped.

## Shape

- `sieve_cache` `src/manager/sieve.cppm:14`

## Connected to

- **owned-by:** [manager](manager.md)
- **looks-like-but-is-not:** the `tiered` provider's cache role ([provider](../storage/provider.md))

## If you change this

- **Hits:** hit rate and `get()` cost; `test_manager` (sieve cases), `bench_manager`
- **Does not hit:** storage

## Surfaces

| Surface | Role |
|---|---|
| manager | only |

## See

- Source: `src/manager/sieve.cppm`
