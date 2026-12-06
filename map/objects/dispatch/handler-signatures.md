---
type: object
cluster: dispatch
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: what module handlers may return and take; command arguments; media kinds, deep links
entity: src/bot/handler.cppm
---

# handler signatures

What a module handler may return (`task<>`, `void`, a string or `task<std::string>`: a text is sent),
how command arguments are parsed into parameters or a struct, and media kinds for `on::media`.

## Why this shape

Checked at compile time with readable messages (`bad_signature`), so a wrong handler fails the build,
not the first update.

## Shape

- `text_result` `src/bot/handler.cppm:40`, `handler_result` `:43`, `command_arg` `:57`, `command_param` `:59`, `command_struct` `:113`
- `media_kind` `src/bot/filters.cppm:9`, `kind_of` `:12`, `deep_link` `:16`

## Connected to

- **joins:** [module-scan](../modules/module-scan.md) rules, [module-tables](../modules/module-tables.md) (calls)
- **looks-like-but-is-not:** the phase 3 filters (ghost)

## If you change this

- **Hits:** every module's compile; `compile_fail/` cases; `test_modules`, `test_handler`
- **Does not hit:** routing order

## Surfaces

| Surface | Role |
|---|---|
| module authors | write handlers |

## See

- Source: `src/bot/handler.cppm`, `src/bot/filters.cppm`
