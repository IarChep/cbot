---
type: object
cluster: transport
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: async TCP socket and listener on the shard's loop; endpoints
entity: src/net/socket.cppm
---

# tcp_socket

`cbot::net::tcp_socket` / `tcp_listener`: async TCP on the calling shard's [event-loop](../core/event-loop.md).

## Why this shape

Every network client (HTTP, Redis, Postgres, MySQL) sits on the same readiness model as the loop, so
a database round trip is a suspension, not a blocked thread.

## Shape

- `endpoint` `src/net/socket.cppm:8`, `tcp_socket` `:27`, `tcp_listener` `:66`; platform code in `src/net/`

## Connected to

- **owned-by:** [tls](tls.md), [http](http.md), storage providers (redis, postgres, mysql: [provider](../storage/provider.md))
- **looks-like-but-is-not:** SQLite, which has no socket and goes through `offload`

## If you change this

- **Hits:** [http](http.md) client and server, [tls](tls.md), redis/postgres/mysql providers; `test_socket`
- **Does not hit:** the sqlite and memory providers

## Surfaces

| Surface | Role |
|---|---|
| library internals | connect, read, write |

## See

- Source: `src/net/socket.cppm`
