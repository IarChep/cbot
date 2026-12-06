---
type: object
cluster: transport
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: HTTP/1.1 client (keep-alive pool per origin), minimal server for webhooks, multipart
entity: src/http/client.cppm
---

# http

`cbot::http::client` (HTTP/1.1, a keep-alive pool per origin, one loop thread), `http::server`
(webhook receiver), `request` / `response`, `multipart_body` (file uploads).

## Why this shape

The Bot API is the only big HTTP consumer: a small client with connection reuse beats a general
library on the hot path. The server answers 400/413/500 and keeps going.

## Shape

- `origin` `src/http/client.cppm:11`, `client` `:22`; `server` `src/http/server.cppm:11`
- `request` `src/http/message.cppm:10`, `response` `:18`; `multipart_body` `src/http/multipart.cppm:13`

## Connected to

- **owns:** [tls](tls.md) streams / [socket](socket.md)s
- **owned-by:** [bot-api](../telegram/bot-api.md) (its `transport`), [update sources](../telegram/updates.md) (webhook server)
- **looks-like-but-is-not:** `tg::api`'s `transport`, a function type tests replace with a fake

## If you change this

- **Hits:** [bot-api](../telegram/bot-api.md), webhooks; `test_http_*`, `test_multipart`
- **Does not hit:** [fake-bot](../testing/fake-bot.md) (it replaces the transport)

## Surfaces

| Surface | Role |
|---|---|
| `cbot::bot` | builds the client from config |

## See

- Source: `src/http/`
