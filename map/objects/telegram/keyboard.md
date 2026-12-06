---
type: object
cluster: telegram
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: tg::keyboard (inline, typed buttons) and reply_keyboard builders
entity: src/tg/keyboard.cppm
---

# keyboard

`cbot::tg::keyboard` (inline buttons, typed data via [button-codec](../buttons/button-codec.md)) and
`reply_keyboard`.

## Why this shape

`kb.button("text", T{...})` encodes a typed struct into the 64-byte callback data; data too big is
stored server-side (collection `buttons`) and the button carries a key.

## Shape

- `keyboard` `src/tg/keyboard.cppm:11`, `reply_keyboard` `:76`, `remove_keyboard()` `:115`

## Connected to

- **joins:** [button-codec](../buttons/button-codec.md), [context](../dispatch/handler-context.md) (`reply(text, kb)` stores big buttons)
- **looks-like-but-is-not:** `tg::inline_keyboard_markup` ([bot-api-types](bot-api-types.md)), the raw type it builds

## If you change this

- **Hits:** [router](../dispatch/router.md) button lookup (by type id), [harness](../testing/harness.md) `press("text")`; `test_button`
- **Does not hit:** reply keyboards' text routing (plain text)

## Surfaces

| Surface | Role |
|---|---|
| handlers | build menus |

## See

- Source: `src/tg/keyboard.cppm`
