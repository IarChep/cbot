---
type: object
cluster: telegram
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: JSON <-> structs by C++26 reflection over yyjson; raw_json, tagged variants
entity: src/json/json.cppm
---

# json

`cbot::json`: JSON to and from C++ structs by static reflection, over yyjson.

## Why this shape

Reflection removes hand-written (de)serializers for the generated Bot API types (hundreds of structs), config, storage rows and
button-free payloads. Key = member name (a trailing `_` dropped); unknown keys ignored; a missing
member without a default is an error; variants pick by a `json_type` tag or by JSON kind; `raw_json`
keeps a subtree as text.

## Shape

- rules: the head comment of `src/json/json.cppm`; `raw_json` `:25`, `enum_name` `:58`, `enum_key` `:77`, `failure` `:85`, `tagged` `:112`

## Connected to

- **joins:** [bot-api-types](bot-api-types.md), [config](../modules/config.md), [collection](../storage/collection.md) values, [jobs](../dispatch/jobs.md) records, [context](../dispatch/handler-context.md) user/chat data
- **looks-like-but-is-not:** [button-codec](../buttons/button-codec.md) (a bit-packed format, not JSON)

## If you change this

- **Hits:** wire format to Telegram, stored JSON in collections (existing rows must still parse), config files; `test_json`
- **Does not hit:** SQL columns made by schema-from-types ([records](../storage/records.md))

## Surfaces

| Surface | Role |
|---|---|
| everything that serializes | parse / serialize |

## See

- Source: `src/json/json.cppm`
