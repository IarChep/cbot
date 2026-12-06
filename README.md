# cbot

A C++26 library for Telegram bots.

- **You write classes, not registrations.** A bot is a set of annotated classes; the library finds
  them at compile time with static reflection.
- **Mistakes fail the build.** A wrong handler signature or two modules with the same command is a
  compile error, not a surprise in production.
- **Fast by construction.** Handlers are coroutines, dispatch is a direct call with no type erasure
  and no virtual calls, and the work is spread over threads, one event loop each.

Everything else comes with it: an HTTP/TLS client, storage drivers and a test bench without Telegram.

## Features

- **Modules found by reflection.** `[[=cbot::module("shop")]]` on a class, `[[=cbot::on::command("buy")]]`
  on a method; `cbot::bot<^^shop>` scans the namespace. Clashing commands, wrong handler signatures and
  dependency cycles are compile errors.
- **Dialogs as plain code.** `co_await c.ask<int>("How old are you?", {.check = cbot::between(1, 150)})`
  waits for the user's next message; wrong answers are retried, `/cancel` ends the dialog.
- **Typed buttons.** A button's data is a struct, packed densely into Telegram's 64 bytes of
  `callback_data` and routed by its type; buttons of an old schema are detected, signed buttons
  (HMAC-SHA256) cannot be forged, data that does not fit is stored server-side.
- **States (FSM)** stored per chat and user, with rules per state; they survive a restart.
- **Storage by role**, chosen by URL: `memory`, `sqlite:`, `postgres://`, `mysql://` (MariaDB),
  `redis://`, `tiered:` (a cache over a persistent role). Typed collections, tables made from the types,
  TTLs, short transactions, a connection pool. Providers are concepts: add your own.
- **Entities and managers**: a typed cache per entity type with an owner shard per key, changes to one
  entity in order, `update` on a copy, write-behind and preloading; SIEVE eviction.
- **Persistent jobs** (`c.jobs().after(10min, reminder{...})`, handled by `[[=cbot::on::job]]`) and
  **services** (shared objects with background `run()`, one per shard or one per bot with `remote<S>`).
- **Shards**: N threads with an event loop each (epoll); a chat is pinned to one shard, so its state
  needs no locks. Crossing shards is explicit and checked at compile time (`on_shard`, `frozen<T>`,
  `foreign<P>`).
- **Cancellation without exceptions** (P2300 "stopped"), structured concurrency (`scope`), async
  generators, `from_callback` for callback-style SDKs.
- **The whole Bot API**, generated from its machine-readable spec; outgoing rate limits per chat and
  global; uploads; long polling or webhooks.
- **Guards, middleware, error handlers**, module texts checked against their arguments at compile time,
  a built-in antiflood module, `/help` from the commands' descriptions.
- **Config** as a plain struct, checked by reflection with every error reported at once; any field
  overridable from the environment (`CBOT__STORAGE__DEFAULT=postgres://...`).
- **Testing without Telegram**: `cbot::testing::harness<^^shop>` runs the bot's modules on a fake Bot
  API, on one shard or several, with virtual time.

## A minimal bot

```cpp
// hello.cppm
export module hello;
import std;
import cbot;

export namespace hello {

struct [[=cbot::module("hello")]] greeter {
  [[=cbot::on::command("hello", "Say hello")]] std::string hi(cbot::context& c) {
    return std::format("Hello, {}!", c.user().first_name);  // a returned string is the reply
  }
  [[=cbot::on::command("add", "Add two numbers: /add 2 3")]] std::string add(cbot::context&, int a, int b) {
    return std::format("{} + {} = {}", a, b, a + b);         // arguments parsed by their types
  }
};

}  // namespace hello
```

```cpp
// main.cpp
import std;
import cbot;
import hello;

int main() try {
  return cbot::bot<^^hello>(cbot::load_config()).run();  // until Ctrl+C
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
```

Run it with `CBOT_TOKEN=<token from @BotFather> ./hello`: without a `config.json` the library takes its
defaults and keeps its data in `cbot.db` (SQLite).

More in [examples/](examples/README.md): one short bot per feature (dialogs, buttons, states,
storage, jobs, services, guards, texts) and a showcase bot that combines them.

## Building

Requirements: Linux, **GCC 16** (C++26 static reflection, modules, `import std`), CMake 4.0+, Ninja,
OpenSSL 3 and SQLite 3. Optional: libpq (PostgreSQL), MariaDB Connector/C (MySQL), Mbed TLS or wolfSSL
instead of OpenSSL. yyjson and wolfSSL come as git submodules: clone with `--recursive`, or `git submodule update --init`.

```sh
cmake --preset openssl            # also: openssl-asan, openssl-tsan, openssl-hardened, openssl-release
cmake --build --preset openssl
ctest --preset openssl
```

A bot uses the library with `add_subdirectory(<path to cbot>)` (or as a git submodule). Guides: [entry point](docs/entry-point.md), [services](docs/services.md),
[managers](docs/managers.md), [storage providers](docs/storage-providers.md).

## Projects used

Libraries:

| Project | Used for | License |
|---|---|---|
| [yyjson](https://github.com/ibireme/yyjson) (submodule) | JSON parsing and writing | MIT |
| [OpenSSL](https://www.openssl.org/) | TLS (default backend) | Apache-2.0 |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [wolfSSL](https://github.com/wolfSSL/wolfssl) (submodule) | TLS, optional backends | Apache-2.0 or GPL-2.0+; GPLv3 or commercial |
| [SQLite](https://sqlite.org/) | the `sqlite:` storage provider | public domain |
| [libpq](https://www.postgresql.org/docs/current/libpq.html) | the `postgres://` provider, optional | PostgreSQL License |
| [MariaDB Connector/C](https://mariadb.com/kb/en/mariadb-connector-c/) | the `mysql://` provider, optional | LGPL-2.1 |
| [telegram-bot-api-spec](https://github.com/PaulSonOfLars/telegram-bot-api-spec) | the source `tools/gen_botapi.py` generates the Bot API from (not shipped) | see its repository |

A build with wolfSSL is bound by its GPLv3 terms; the default build (OpenSSL) is not.

Designs studied and followed: [aiogram](https://github.com/aiogram/aiogram) and
[python-telegram-bot](https://github.com/python-telegram-bot/python-telegram-bot) (bot-side
conveniences), [Tokio](https://tokio.rs/) and Go (the event loop and its benchmarks),
[Seastar](https://seastar.io/) (shard per core), P2300 `std::execution` (cancellation as "stopped"),
Swift's and Rust's sendability rules (crossing shards), SIEVE (Zhang et al., NSDI'24, with libCacheSim
as the reference) for the managers' cache, Project Fluent for the translations to come.

## License

[MIT](LICENSE) © 2026 yarch. The dependencies keep their own licenses (above).
