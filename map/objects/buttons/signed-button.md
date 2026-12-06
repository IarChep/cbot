---
type: object
cluster: buttons
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: [[=cbot::signed_button]], HMAC-SHA256 over the packed data with config button_secret
entity: src/button/hmac.cppm
---

# signed button

`[[=cbot::signed_button{}]]` on a button type adds the first 32 bits of HMAC-SHA256(secret, id | check |
M), so a client cannot forge the data (approve a review it should not).

## Why this shape

One portable SHA-256/HMAC (checked against FIPS 180-4 and RFC 4231 vectors) instead of a wrapper per
TLS backend. The secret is config `button_secret`, set before the shards start, then only read.

## Shape

- `sha256_state` `src/button/hmac.cppm:19`; `g_secret` `src/button/codec.cppm:36`, the tag `:40`; `signed_button` `src/button/annotations.cppm:50`

## Connected to

- **joins:** [button-codec](button-codec.md), [config](../modules/config.md)
- **looks-like-but-is-not:** [tls](../transport/tls.md) crypto

## If you change this

- **Hits:** every signed button in users' chats (a secret change invalidates them); `test_button`
- **Does not hit:** unsigned buttons

## Surfaces

| Surface | Role |
|---|---|
| operators | set `button_secret` |

## See

- Source: `src/button/hmac.cppm`
