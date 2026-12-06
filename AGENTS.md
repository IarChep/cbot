# cbot - agent entry

cbot is a C++26 library for Telegram bots (GCC 16 static reflection, C++ modules, concepts,
coroutines). Repository: [github.com/IarChep/cbot](https://github.com/IarChep/cbot), branch `main`.
Paths below are relative to this file. A workspace may hold this repository as a submodule `lib/`.

## Where things live

| Path | What it holds |
|---|---|
| [CONTEXT.md](CONTEXT.md) | how to change the library: source clusters, process, check |
| [map/](map/AGENTS.md) | a card per noun and process, and what a change hits ([effects](map/effects/CONTEXT.md)) |
| [examples/](examples/README.md) | one short bot per feature and a showcase bot |
| `src/`, `tests/`, `bench/` | the library, one test per area, the benchmarks |
| `cmake/`, `tools/` | build helpers and presets' toolchain; scripts, the Bot API generator, `probes/` (evidence) |
| `docs/*.md` | user guides: [entry point](docs/entry-point.md), [managers](docs/managers.md), [services](docs/services.md), [storage providers](docs/storage-providers.md) |
| `docs/dev/` | [build.md](docs/dev/build.md), [gotchas.md](docs/dev/gotchas.md), [design-facts.md](docs/dev/design-facts.md) |
| [docs/superpowers/](docs/superpowers/CONTEXT.md) | the design pipeline: specs → plans → reviews, each with a `status:` ([specs](docs/superpowers/specs/_index.md), [plans](docs/superpowers/plans/_index.md)) |
| `deps/` | yyjson (git submodule); do not load |

## Route by task

| If | Read |
|---|---|
| where things stand / what is next | [specs/_index.md](docs/superpowers/specs/_index.md), [plans/_index.md](docs/superpowers/plans/_index.md): `status: active` or `next` |
| writing a spec or plan, executing or accepting one | [docs/superpowers/CONTEXT.md](docs/superpowers/CONTEXT.md) |
| changing library code | [CONTEXT.md](CONTEXT.md), then [map/effects/CONTEXT.md](map/effects/CONTEXT.md) for what the change hits |
| building, testing, benchmarking, perf | [docs/dev/build.md](docs/dev/build.md) |
| cancellation, `boxed<T>`, virtual time | [docs/dev/design-facts.md](docs/dev/design-facts.md) |
| writing a bot on cbot, or an example | [README.md](README.md), [examples/](examples/README.md), `docs/*.md` |

## Hard rules

- Code, comments, commit messages and user docs in English; specs, plans and their journals
  (`docs/superpowers/`) in Russian.
- Quality bar: the best available design from serious prior art, maximum speed with no hot-path
  overhead (no type erasure or virtual calls in dispatch), no leaks and no races. Zero sanitizer
  reports is an acceptance gate.
- A red test first, then the code; build only the affected targets, the full suite per change set.
- Never print or commit a bot token or a `config.json` with one; never run a bot against Telegram
  without the owner's permission.
- Do not push without the owner's word.
