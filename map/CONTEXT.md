# How to walk the map

## Inputs
- Reference (every run): `_meta/schema.md`
- Working (this run): the one card you came for, from `objects/<cluster>/_index.md`

Do NOT load a whole `objects/` folder: the indexes exist so you open one card.

## Process
1. Find the noun in its cluster's `_index.md` (the cluster list: [objects/CONTEXT.md](objects/CONTEXT.md)).
2. Read the card; follow its `See` to the source before you edit. A card that disagrees with the code
   is wrong: fix the card in the same change.
3. Before a change, open what [effects/CONTEXT.md](effects/CONTEXT.md) lists for it.

## Universes
- **live**: in force; cite and implement against it.
- **leftover**: still there, not the main path: `tools/migrate_cbot_kv.sql` and `tests/test_migrate_kv.cpp`
  (the pre-collections `cbot_kv` table); `src/core/win/`, `src/tls/schannel.cppm` (Windows only, not
  built on this Linux machine since the move of 2026-11-19).
- **ghost**: the phase 3 simple API (`cbot::app`, the public router, lambda handlers, filters as
  objects) was removed in plan 5a (`2223895`): specs and old plans still name it. Fluent translations
  (spec phase 5, part 5b) are designed, not built: `i18n` is the live one.

## Name collisions

| Word | Means here |
|---|---|
| module | a C++ module (`export module cbot.x`, a file in `src/`) **or** a bot module (`[[=cbot::module("name")]]`, a struct of handlers: `objects/modules/`). Cards say "C++ module" for the first. |
| bot | `cbot::bot<^^roots>`, the entry point (`src/app/`) **or** `src/bot/`, the dispatch internals **or** `../bot/`, the school literature bot that uses the library |
| app | `src/app/` (entry point and config) **or** C++ module `cbot.modules` in `src/modules/app.cppm`; the phase 3 `cbot::app` is a ghost |
| services | `cbot::services`, the per-shard bundle a context reaches (api, storage, managers, jobs) **or** a user's `[[=cbot::service]]` type injected into modules |
| pool | `storage::pool`, database connections per shard and role **or** `blocking_pool`, the offload threads |
| dialog / fsm | `ask()`, a handler that waits for the next update (a parked session) **or** `c.state()`, a stored state that state rules route by |
| router | `detail::router`, internal rule selection; there is no public router since 5a |
| testing | C++ module `cbot.testing` = `tests/testing.cppm` (`expect`, `finish`) **or** `cbot.testing.bot` / `.harness` in `src/testing/` (a fake Telegram for bots' tests) |
| entity / collection | `[[=cbot::entity]]` types owned by a `manager` (one owner shard per key) **or** a `storage::collection<K, V>` (a table or key space, no owner) |
