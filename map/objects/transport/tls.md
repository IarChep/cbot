---
type: object
cluster: transport
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: TLS client stream; backend picked at build time (openssl, wolfssl, mbedtls, schannel)
entity: src/tls/tls.cppm
---

# tls_stream

`cbot::tls::tls_stream`: a TLS client stream over a [socket](socket.md); the engine is chosen at build
time (`CBOT_TLS_*`), no virtual calls.

## Why this shape

The engine is a concept (`tls_engine`) and a `using default_engine`, so the hot path is direct calls.
The presets choose OpenSSL on Linux (`openssl*`); schannel is the Windows backend (leftover here).

## Shape

- selection `src/tls/tls.cppm:7-13`, `tls_stream` `:34`; backends `src/tls/{openssl,wolfssl,mbedtls,schannel}.cppm`;
  `tls_config` `src/tls/config.cppm`; build switch `cmake/CbotTls.cmake`

## Connected to

- **owns:** a [socket](socket.md)
- **owned-by:** [http](http.md) client

## If you change this

- **Hits:** [http](http.md) client (the Bot API's transport); `test_tls`; presets in `CMakePresets.json`
- **Does not hit:** the webhook server (`src/http/server.cppm` imports no TLS: plain HTTP)

## Surfaces

| Surface | Role |
|---|---|
| build | `CBOT_TLS` picks one |

## See

- Source: `src/tls/tls.cppm`
