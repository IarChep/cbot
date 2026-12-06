---
type: object
cluster: core
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: cbot::error with a captured stack and its kinds (net, tls, http, api, config, storage); log
entity: src/core/error.cppm
---

# error and log

`cbot::error` (base of every library exception, stack captured where constructed) and `cbot::log`.

## Why this shape

One base with `std::stacktrace` gives a stack in the log for every failure without macros; storage
errors carry a code (`storage_errc`) because retry rules depend on it (unavailable, unknown_outcome,
timeout). `log::fmt` captures the caller's location.

## Shape

- `error` `src/core/error.cppm:7`; `net_error` `:13`, `tls_error` `:20`, `http_error` `:24`, `api_error` `:28`,
  `config_error` `:36`, `storage_errc` `:41`, `storage_error` `:54`
- `log::level` `src/core/log.cppm:7`, `log::fmt` `:11`

## Connected to

- **joins:** [pool](../storage/pool.md) retry (`with_retry` reads `storage_errc`), [router](../dispatch/router.md) error reports
- **looks-like-but-is-not:** `dialog_cancelled` and `handler_timeout` ([dialog](../dispatch/dialog.md)): flow signals derived from `error`, not failures

## If you change this

- **Hits:** every `catch` on a kind; log output format seen by the bot's operators
- **Does not hit:** cancellation ([task](task.md): `stopped` is not an exception)

## Surfaces

| Surface | Role |
|---|---|
| bot operators | read the log |

## See

- Source: `src/core/error.cppm`, `src/core/log.cppm`
