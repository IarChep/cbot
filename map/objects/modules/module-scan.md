---
type: object
cluster: modules
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: compile-time namespace scan for modules, services, entities, providers; module rules checks
entity: src/modules/scan.cppm
---

# module scan and rules

`cbot::bot<^^shop>` scans namespace `shop` and those inside it for marked classes; `rules_error<M>()`
checks each module's handlers at compile time and names module, handler and rule.

## Why this shape

Only what is imported where the bot is declared is visible, so the usual layout is one project module
that `export import`s every bot module; `expect_modules(n)` turns a forgotten import into a compile
error. `members_of` has no order: modules sort by `priority`, then name, so catch-all order never
depends on imports. Errors read like "module 'catalog': handler 'show': on::button handler takes
(context&, T)".

## Shape

- `expect_modules` `src/modules/scan.cppm:22`, `collect` `:50`, `found` `:59`, `register_providers` `:183`, `register_collection_impls` `:227`, `found_services` `:319`
- `rules_error_of` `src/modules/rules.cppm:165`, `rules_error` `:271`

## Connected to

- **joins:** [module-annotations](module-annotations.md), [module-tables](module-tables.md), [injection](injection.md), [provider](../storage/provider.md) (user providers), [entity-policy](../managers/entity-policy.md)
- **looks-like-but-is-not:** a runtime plugin registry: there is none

## If you change this

- **Hits:** compile time of every bot; what a bot contains; `compile_fail/` cases; `test_modules`, `test_entry`
- **Does not hit:** runtime dispatch speed

## Surfaces

| Surface | Role |
|---|---|
| bot authors | see its compile errors |

## See

- Source: `src/modules/scan.cppm`, `src/modules/rules.cppm`
