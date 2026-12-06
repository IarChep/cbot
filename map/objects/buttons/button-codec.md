---
type: object
cluster: buttons
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: typed button data <-> 64-byte callback_data; schema by reflection, stale detection, server-stored data
entity: src/button/codec.cppm
---

# button codec

A button's data is a struct; the codec packs it into Telegram's 64-byte `callback_data` and back:
`N = id + 2^16 * (check + 2^12 * M)`, written as text over an alphabet.

## Why this shape

`id` (16 bits: `[[=cbot::button_id(n)]]` or a hash of the qualified name) lets the router find the
handler with one lookup; `check` (a 12-bit schema hash) makes a button of an old schema report "stale"
instead of decoding into wrong values. The schema is a mixed-radix number, so no fractional bit is lost
per field; the UTF-8 alphabet holds 459 bits in 64 bytes against 384 for base64. Data that does not fit
is stored server-side (collection `buttons`, id 0) and the button carries a key.

## Shape

- `button_tag_t` `src/button/codec.cppm:66`, `encode_button` `:95`, `peek_tag` `:108`, `button_status` `:116`,
  `decoded_button` / `decode_button` `:123`, `stored_button` `:156`, `store_button` `:182`, `stored_button_key` `:199`
- schema `src/button/schema.cppm` (`pack_parts` `:494`), numbers `src/button/bignum.cppm:12`, text `src/button/text.cppm`
- type annotations `range`, `required`, `max_len`, `button_id`, `signed_button`: `src/button/annotations.cppm`

## Connected to

- **joins:** [keyboard](../telegram/keyboard.md) (encodes), [router](../dispatch/router.md) (`peek_tag`, typed rules), [dialog](../dispatch/dialog.md) (`ask<T>` decodes), [signed-button](signed-button.md), `bot_data::buttons` ([collection](../storage/collection.md))
- **looks-like-but-is-not:** [json](../telegram/json.md)

## If you change this

- **Hits:** every button already sent to users (a format change makes them stale); `test_button`, `test_fuzz_smoke`; `[[=cbot::button_id]]` pins ids across renames
- **Does not hit:** reply keyboards (plain text)

## Surfaces

| Surface | Role |
|---|---|
| users | press buttons sent months ago |

## See

- Source: `src/button/codec.cppm`, `src/button/schema.cppm`
