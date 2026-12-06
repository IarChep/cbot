---
type: object
cluster: testing
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: check_provider(url), the conformance suite every storage provider must pass
entity: src/testing/storage_checks.cppm
---

# storage checks

`cbot::storage::testing::check_provider("mine://test")`: the provider conformance suite, the same for
built-in providers and for a plugin.

## Why this shape

Providers are concepts ([provider](../storage/provider.md)): compile-time conformance says nothing about
behaviour (TTL, versions, batches, errors), so one runtime suite checks it.

## Shape

- `check_options` `src/testing/storage_checks.cppm:14`, `check_report` `:22`, `check_provider` `:40`

## Connected to

- **joins:** [provider](../storage/provider.md), [roles](../storage/roles.md) (`register_provider`)

## If you change this

- **Hits:** every provider's test (`test_storage`, `test_postgres`, `test_mysql`, `test_redis`); `../../docs/storage-providers.md`
- **Does not hit:** bots

## Surfaces

| Surface | Role |
|---|---|
| provider authors | run it |

## See

- Source: `src/testing/storage_checks.cppm`
