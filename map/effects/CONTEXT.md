# effects - before a change, open these cards

A catalog: find what you are changing, open the cards listed, read their **If you change this**. It does
not repeat the waterfalls; if this list and a card disagree, fix the card.

## Inputs
- Reference (every run): `../_meta/schema.md`
- Working (this run): the cards named in the row of your change

## Inside the library

| If you are changing | Open |
|---|---|
| the event loop, timers, `offload`, manual time | [event-loop](../objects/core/event-loop.md), [harness](../objects/testing/harness.md), [pool](../objects/storage/pool.md) |
| `task`, cancellation, stop tokens | [task](../objects/core/task.md), [scope](../objects/core/scope.md), [sync](../objects/core/sync.md) |
| shards, `on_shard`, `frozen` / `foreign` | [shards](../objects/core/shards.md), [dispatcher](../objects/dispatch/dispatcher.md), [manager](../objects/managers/manager.md), [antiflood](../objects/dispatch/antiflood.md) |
| a sync primitive | [sync](../objects/core/sync.md), [pool](../objects/storage/pool.md), [manager](../objects/managers/manager.md) |
| HTTP, TLS, sockets | [http](../objects/transport/http.md), [tls](../objects/transport/tls.md), [socket](../objects/transport/socket.md), [bot-api](../objects/telegram/bot-api.md) |
| the Bot API types (regenerate) | [botapi-codegen](../processes/botapi-codegen.md), [bot-api-types](../objects/telegram/bot-api-types.md), [json](../objects/telegram/json.md) |
| JSON rules | [json](../objects/telegram/json.md), [collection](../objects/storage/collection.md), [config](../objects/modules/config.md) |
| how an update reaches a handler | [update-turn](../processes/update-turn.md), [dispatcher](../objects/dispatch/dispatcher.md), [router](../objects/dispatch/router.md) |
| `ask()`, dialogs, `/cancel` | [dialog process](../processes/dialog.md), [dialog](../objects/dispatch/dialog.md), [dispatcher](../objects/dispatch/dispatcher.md) |
| `context` (any member) | [handler-context](../objects/dispatch/handler-context.md): a C++ module interface most of the tree imports |
| FSM states | [fsm](../objects/dispatch/fsm.md), [router](../objects/dispatch/router.md) |
| jobs | [job-fire](../processes/job-fire.md), [jobs](../objects/dispatch/jobs.md) |
| annotations, the scan, module rules | [module-annotations](../objects/modules/module-annotations.md), [module-scan](../objects/modules/module-scan.md), [module-tables](../objects/modules/module-tables.md) |
| constructor injection, services | [injection](../objects/modules/injection.md), [start-stop](../processes/start-stop.md) |
| start and stop order | [start-stop](../processes/start-stop.md), [bot-entry](../objects/modules/bot-entry.md), [fake-bot](../objects/testing/fake-bot.md), [harness](../objects/testing/harness.md) |
| config fields, `CBOT__` overrides | [config](../objects/modules/config.md), [roles](../objects/storage/roles.md) |
| button data format, button ids | [button-codec](../objects/buttons/button-codec.md), [signed-button](../objects/buttons/signed-button.md), [keyboard](../objects/telegram/keyboard.md), [router](../objects/dispatch/router.md) |
| a storage provider or the provider concepts | [provider](../objects/storage/provider.md), [storage-checks](../objects/testing/storage-checks.md), [roles](../objects/storage/roles.md) |
| SQL statements, schema from types, TTL purge | [records](../objects/storage/records.md), [sql-engine](../objects/storage/sql-engine.md), [storage-write](../processes/storage-write.md) |
| collections, the library's own data | [collection](../objects/storage/collection.md), [handler-context](../objects/dispatch/handler-context.md) (`bot_data`) |
| entities, managers, caching | [manager-update](../processes/manager-update.md), [manager](../objects/managers/manager.md), [entity-policy](../objects/managers/entity-policy.md), [sieve-cache](../objects/managers/sieve-cache.md) |
| the test bench | [fake-bot](../objects/testing/fake-bot.md), [harness](../objects/testing/harness.md) |

## From outside the library (nothing inside names these)

| Consumer | What it depends on |
|---|---|
| bots built on the library (in the development workspace: `bot/`, the literature bot, `add_subdirectory` of `lib/`) | the public API (`import cbot;`), [harness](../objects/testing/harness.md) in `bot/tests/test_lit.cpp`, the stored formats of [collection](../objects/storage/collection.md), [jobs](../objects/dispatch/jobs.md), [button-codec](../objects/buttons/button-codec.md) |
| `../examples/` (one bot per feature, the showcase; ctest label `examples`) | the public API (`import cbot;`): [module-annotations](../objects/modules/module-annotations.md), [handler-context](../objects/dispatch/handler-context.md), [dialog](../objects/dispatch/dialog.md), [button-codec](../objects/buttons/button-codec.md), [fsm](../objects/dispatch/fsm.md), [manager](../objects/managers/manager.md), [jobs](../objects/dispatch/jobs.md), [injection](../objects/modules/injection.md), [harness](../objects/testing/harness.md); their comments describe these: keep them true |
| deployed databases (`bot/config.json` storage, the `litbot` Postgres) | tables and rows made by [records](../objects/storage/records.md) and [collection](../objects/storage/collection.md) |
| `build/<preset>` | build trees; in the development workspace, symlinks to another disk (its `docs/dev/build.md`) |
| `docs/*.md` user guides (inside the library, but nothing in `src/` names them) | the APIs on [bot-entry](../objects/modules/bot-entry.md), [manager](../objects/managers/manager.md), [injection](../objects/modules/injection.md), [provider](../objects/storage/provider.md) |
| buttons and signed buttons already in users' chats | [button-codec](../objects/buttons/button-codec.md), [signed-button](../objects/buttons/signed-button.md), config `button_secret` |
