---
type: object
cluster: telegram
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: tg::input_file, a file id, URL or local upload; uploads turn a call into multipart
entity: src/tg/input_file.cppm
---

# input_file

`cbot::tg::input_file`: a file to send: an existing file id, a URL, or bytes to upload.

## Why this shape

Parameters are serialized before the call returns; a local file collected during serialization turns
the request into `multipart/form-data` ([http](../transport/http.md)).

## Shape

- `chat_id_t` `src/tg/input_file.cppm:8`, `upload_collector` `:11`, `input_file` `:19`

## Connected to

- **joins:** [bot-api](bot-api.md), [http](../transport/http.md) multipart
- **looks-like-but-is-not:** `tg::document` (a received file)

## If you change this

- **Hits:** `reply_document` / `reply_photo` ([context](../dispatch/handler-context.md)), [fake-bot](../testing/fake-bot.md) document recording; `test_tg_media`
- **Does not hit:** text sends

## Surfaces

| Surface | Role |
|---|---|
| handlers | send files |

## See

- Source: `src/tg/input_file.cppm`
