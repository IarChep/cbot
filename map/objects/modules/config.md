---
type: object
cluster: modules
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: cbot::config and its reflection checks; CBOT__A__B env overrides; secrets from files
entity: src/app/config.cppm
---

# config

`cbot::config`: the library's settings (token, storage roles, collections, webhook, timeouts), parsed
and checked by reflection; each module's section is checked the same way (`modules.<name>`).

## Why this shape

Every field read on its own, so all errors come at once with their paths; unknown keys listed (typos);
any field overridden from the environment by `CBOT__<FIELD>[__<FIELD>...]`; `[[=cbot::range]]`,
`[[=cbot::required]]`, `[[=cbot::secret]]` (`@file:<path>`) on fields. The real token never needs to be
in a file.

## Shape

- `collection_config` `src/app/config.cppm:14`, `config` `:29`, `prepared_config` `:86`, `parse_config` `:94`
- checks: `src/app/config_check.cppm` (`env_source` `:21`, `config_report` `:30`)

## Connected to

- **produces:** settings for [bot-entry](bot-entry.md), [roles](../storage/roles.md), [collection](../storage/collection.md) overrides, [injection](injection.md) module/service configs
- **joins:** [json](../telegram/json.md)

## If you change this

- **Hits:** every deployment's `config.json` and environment (the literature bot: `../bot/config.example.json`, `CBOT__STORAGE__DEFAULT`); `test_config`
- **Does not hit:** compiled-in module annotations

## Surfaces

| Surface | Role |
|---|---|
| operators | write `config.json`, set `CBOT__*` |

## See

- Source: `src/app/config.cppm`, `src/app/config_check.cppm`
