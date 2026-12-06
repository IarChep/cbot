# objects - one card per noun of the library

Clustered by the question an editor asks, not by folder. Each cluster has a generated `_index.md`.

| Cluster | Nouns | Source |
|---|---|---|
| [core](core/_index.md) | event loop, task, scope, sync, shards, callback, generator, boxed, error and log | `src/core/` |
| [transport](transport/_index.md) | socket, TLS stream, HTTP | `src/net/`, `src/tls/`, `src/http/` |
| [telegram](telegram/_index.md) | Bot API client, generated types, keyboards, input files, update sources, JSON | `src/tg/`, `src/json/` |
| [dispatch](dispatch/_index.md) | dispatcher, update queue, router, context, dialog, FSM, jobs, antiflood, i18n, handler signatures | `src/bot/` |
| [modules](modules/_index.md) | annotations, scan and rules, handler tables, injection and services, entry point, config | `src/modules/`, `src/app/` |
| [buttons](buttons/_index.md) | typed button codec, signed buttons | `src/button/` |
| [storage](storage/_index.md) | providers, URL, pool, SQL engine, database facade, collections, records and schema, roles | `src/storage/` |
| [managers](managers/_index.md) | manager, entity policy, SIEVE cache | `src/manager/` |
| [testing](testing/_index.md) | fake bot, harness, provider checks | `src/testing/` |

## Check
A new card: copied from `../_templates/object.md`, frontmatter per `../_meta/schema.md`, then
`python -I _tools/index.py lib/map/objects/<cluster>` from the repo root.
