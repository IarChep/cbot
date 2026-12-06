---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: []
produces: [../objects/telegram/bot-api-types.md]
description: the community Bot API spec (pinned commit) to src/tg/gen/ by tools/gen_botapi.py
---

# botapi-codegen

`python tools/gen_botapi.py [spec.json | URL]` (from `lib/`) writes the Bot API modules from the
community machine-readable spec.

## Input → Movement → Output

Input: `api.json` of `PaulSonOfLars/telegram-bot-api-spec` at a pinned commit (`SPEC_URL`). Movement:
map names and types (snake_case, `from_`, `int64`, `input_file`, `chat_id_t`, variants with
`json_type` tags, self-containing fields as `shared_ptr<const T>`). Output: `src/tg/gen/types.cppm`,
`methods.cppm`, `api_methods.cppm`, `methods.cpp`.

## Why this shape

A pinned spec makes the output reproducible; JSON of every method is instantiated once in the library
(`methods.cpp`), not in each caller.

## Steps

1. Run the script (`tools/gen_botapi.py`, docstring at the top); review the diff of `src/tg/gen/`.
2. Rebuild everything (every importer of `cbot.tg.api`); run `test_tg_*`, `test_bot_api`.

## If you change this

- **Hits:** the whole tree's compile; [json](../objects/telegram/json.md) mapping rules
- **Does not hit:** hand-written [keyboard](../objects/telegram/keyboard.md), [input-file](../objects/telegram/input-file.md)

## Surfaces

| Surface | Role |
|---|---|
| maintainers | run on a Bot API update |

## See

- Source: `tools/gen_botapi.py`
