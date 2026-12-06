---
type: object
cluster: managers
universe: live
status: verified
verified: 2026-12-06 @ 10de1eb
description: [[=cbot::entity("name")]] with a [[=cbot::key]]; policy annotations cache, ttl, write_behind, preload, turn_timeout
entity: src/manager/entity.cppm
---

# entity and its policy

A struct marked `[[=cbot::entity("users")]]` with one `[[=cbot::key]]` field, stored as the collection of
that name; its policy comes from annotations on the type: `cache(n)`, `ttl`, `write_behind(d)`,
`preload`, `turn_timeout`.

## Why this shape

Policy on the type keeps the call sites plain (`c.manager<user>()`); a string in a class template
argument does not compile in GCC 16, so role and table come from config `"collections.<name>"`.
`entity_type<T>` is a concept that names what is wrong (`entity_error<T>()`).

## Shape

- `entity_t` `src/manager/entity.cppm:18`, `cache_t` `:24`, `ttl_t` `:30`, `write_behind_t` `:37`, `preload_t` `:43`, `turn_timeout_t` `:47`, `entity_policy` `:52`, `entity_type` `:144`

## Connected to

- **joins:** [manager](manager.md), [collection](../storage/collection.md), [module-scan](../modules/module-scan.md) (finds entities under the roots), [config](../modules/config.md)
- **looks-like-but-is-not:** a button data struct ([button-codec](../buttons/button-codec.md)) or a job payload ([jobs](../dispatch/jobs.md))

## If you change this

- **Hits:** every entity type's compile; `test_manager`
- **Does not hit:** collections without an entity

## Surfaces

| Surface | Role |
|---|---|
| bot authors | annotate entities |

## See

- Source: `src/manager/entity.cppm`
