---
type: object
cluster: telegram
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: generated Bot API types and methods (tools/gen_botapi.py); never hand-edited
entity: src/tg/gen/types.cppm
---

# Bot API types (generated)

`cbot::tg::update`, `message`, ... and the method parameter structs: generated from the community
machine-readable Bot API spec by `tools/gen_botapi.py`.

## Why this shape

The full Bot API (phase 2) is ~6,000 lines of structs; hand-writing drifts. Names are snake_case,
`from` becomes `from_` ([json](json.md) drops the trailing `_`); optional struct fields are
[boxed](../core/boxed.md).

## Shape

- `src/tg/gen/types.cppm` (types), `src/tg/gen/methods.cppm` (parameter structs), `src/tg/gen/api_methods.cppm` (the api's short calls, declared), `src/tg/gen/methods.cpp` (defined: each method's JSON instantiated once, in the library)
- generator: `tools/gen_botapi.py`

## Connected to

- **owned-by:** [bot-api](bot-api.md); read by [context](../dispatch/handler-context.md), `update_info`
- **joins:** [json](json.md), [boxed](../core/boxed.md)

## If you change this

- **Hits:** regenerate, never edit by hand: every module that imports `cbot.tg.api`; compile time of the whole tree
- **Does not hit:** [keyboard](keyboard.md) builders (hand-written over these types)

## Surfaces

| Surface | Role |
|---|---|
| `tools/gen_botapi.py` | writes them |

## See

- Source: `src/tg/gen/`, `tools/gen_botapi.py`
