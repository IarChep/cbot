---
type: object
cluster: modules
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: compile-time dispatch tables, a generated direct call per rule, guards; uniqueness checks
entity: src/modules/tables.cppm
---

# module tables

The dispatch tables of `cbot::bot`, made at compile time from the modules' annotated methods: each entry
holds a generated function that takes the shard's module instance and calls the method directly.

## Why this shape

The quality bar forbids type erasure and virtual calls in dispatch: a function pointer to a generated
direct call per rule. Guards are a second generated function, so a refused rule lets selection go on.
Commands, button types and states are unique across modules (a compile error naming both).

## Shape

- `handler_info` `src/modules/tables.cppm:20`, `everywhere_info` `:45`, update predicates `:91-105`, `tables` `:408`
- consumed as `detail::module_rules` ([router](../dispatch/router.md))

## Connected to

- **produces:** `module_rules` for the [router](../dispatch/router.md)
- **joins:** [module-scan](module-scan.md), [injection](injection.md) (the shard's module instances), [handler-signatures](../dispatch/handler-signatures.md)

## If you change this

- **Hits:** routing of every update; `bench_dispatch`; `test_routing`, `test_modules`
- **Does not hit:** the dialog path ([dispatcher](../dispatch/dispatcher.md))

## Surfaces

| Surface | Role |
|---|---|
| router | reads them |

## See

- Source: `src/modules/tables.cppm`
