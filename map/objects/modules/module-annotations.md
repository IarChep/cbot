---
type: object
cluster: modules
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: the annotations a bot author writes, module, service, on::command/button/state/job..., priority
entity: src/modules/annotations.cppm
---

# module annotations

The C++26 annotations that declare a bot: `[[=cbot::module("name")]]`, `[[=cbot::service("name")]]`,
`[[=cbot::single]]`, and the rules `cbot::on::command`, `button`, `state`, `text`, `media`, `edited`,
`channel_post`, `inline_query`, `middleware`, `error`, `job`; `priority`, `timeout`, `guard`,
`on_interrupted<&f>`, `on_dialog_interrupted`, `everywhere`, `disabled`.

## Why this shape

The bot is what the scan finds: annotations replace registration code, and reflection reads them at
compile time, so the tables are static. A string in an annotation must come from
`std::define_static_string` (gotchas).

## Shape

- `priority` `src/modules/annotations.cppm:20`, `everywhere` `:27`, `service` `:40`, `single` `:42`, `guard` `:47`,
  `timeout` `:53`, `on_interrupted` `:59`, `on_dialog_interrupted` `:64`, `command` `:74`, `button` `:79`, `state` `:87`, `text` `:92`, `media` `:100`
- button-type annotations (`range`, `max_len`, `button_id`, ...): `src/button/annotations.cppm` ([button-codec](../buttons/button-codec.md))

## Connected to

- **joins:** [module-scan](module-scan.md) (reads them), [module-tables](module-tables.md) (builds rules), [injection](injection.md) (services)
- **looks-like-but-is-not:** `[[=cbot::entity]]` and its policy ([entity-policy](../managers/entity-policy.md))

## If you change this

- **Hits:** every bot's source (the literature bot `../bot/src/lit/`); [module-scan](module-scan.md) rules; docs `../../docs/entry-point.md`; `test_modules`, `compile_fail/`
- **Does not hit:** the runtime path (tables are already built)

## Surfaces

| Surface | Role |
|---|---|
| bot authors | annotate |

## See

- Source: `src/modules/annotations.cppm`
