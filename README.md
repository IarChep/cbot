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

## How a bot is put together

A bot is what `cbot::bot<^^ns>` finds in namespace `ns` at compile time: **modules** (handlers),
**services** (shared objects and background work) and **entities** (stored types with a manager). Each
shard (thread) gets its own instances, made in its own thread, so none of them needs a lock.

### Modules

A module is a class of handlers. Each annotated method is a rule: a command, a button type, a state,
text, media, an edited message, an inline query, or a persistent job.

```cpp
struct [[=cbot::module("shop")]] shop {
  [[=cbot::on::command("buy", "Buy an item: /buy 3")]] cbot::task<> buy(cbot::context& c, int item);
  [[=cbot::on::button]] cbot::task<> open(cbot::context& c, open_item b);  // b: the button's data struct
  [[=cbot::on::job]] cbot::task<> remind(cbot::job_context& j, reminder r);
};
```

A handler takes `cbot::context&` (the update, replies, `ask()`, storage, texts) and returns `task<>`,
`void` or a string to send. Command arguments are parsed into the parameters by their types. A module's
constructor asks for what it needs, and the library supplies it: `tg::api&`, `storage::database&`, a
storage role, `cbot::manager<E>&`, `cbot::jobs_t&`, another module, a service, its own `const config&`
(from `"modules": {"shop": {...}}` in the config), or an object given with `bot.provide(obj)`.

### States (FSM)

A state is stored per chat and user; while it is set, the rules for that state take the user's updates
first. Unlike a dialog with `ask()`, it survives a restart of the bot. `/cancel` clears it.

```cpp
enum class order_step { size, address };

struct [[=cbot::module("orders")]] orders {
  [[=cbot::on::command("order")]] cbot::task<> start(cbot::context& c);        // c.state().set(order_step::size)
  [[=cbot::on::state(order_step::size)]] cbot::task<> size(cbot::context& c);  // set(order_step::address, order{...})
  [[=cbot::on::state(order_step::address)]] cbot::task<> address(cbot::context& c);  // data<order>(), clear()
};
```

### Middleware, guards and error handlers

- `[[=cbot::on::middleware]] task<> f(context&, cbot::next n)` wraps the module's handlers: code before
  and after `co_await n()`. With `cbot::everywhere` it wraps every module's.
- `[[=cbot::guard<&f>{}]]` on a handler or a module: the rule applies only when `f(const context&)` says
  so; otherwise selection moves on to the next rule.
- `[[=cbot::on::error]] task<> f(context&, std::exception_ptr)` gets the module's failures (with
  `cbot::everywhere`, every module's); without one, the failure is logged and the user gets a short
  "something went wrong".

```cpp
struct [[=cbot::module("admin")]] admin {
  struct config { std::int64_t owner = 0; };  // "modules": {"admin": {"owner": 123}}
  std::int64_t owner;
  explicit admin(const config& c) : owner(c.owner) {}
  bool is_owner(const cbot::context& c) const { return c.user().id == owner; }

  [[=cbot::on::command("stats"), =cbot::guard<&admin::is_owner>{}]] std::string stats(cbot::context&);
  [[=cbot::on::middleware]] cbot::task<> timing(cbot::context& c, cbot::next n);
  [[=cbot::on::error]] cbot::task<> failed(cbot::context& c, std::exception_ptr e);
};
```

### Services

A service is a part of the bot that is not a handler: a client of another API, a cache, a counter,
background work. Modules get it through their constructors. It is made before the modules and stopped
after them; its optional `run()` is spawned once the bot starts and cancelled when it stops. By
default there is one per shard; `[[=cbot::single]]` makes one for the whole bot, reached from any
shard with `cbot::remote<S>::call` (a message to its shard, no locks).

```cpp
struct [[=cbot::service("visits"), =cbot::single]] visits {
  std::int64_t count = 0;
  std::int64_t visit() { return ++count; }
  cbot::task<> run();  // e.g. a tick every minute with cbot::every(1min)
};

struct [[=cbot::module("counter")]] counter {
  cbot::remote<visits>& v;
  explicit counter(cbot::remote<visits>& r) : v(r) {}
  [[=cbot::on::command("visit")]] cbot::task<std::string> visit(cbot::context&);  // co_await v.call(&visits::visit)
};
```

### Entities and managers

An entity is a stored type with a key; its policy (cache size, TTL, write-behind, preload) is written
on the type. Its manager, `c.manager<T>()` or a constructor parameter `cbot::manager<T>&`, keeps a
cache, gives each key an owner shard, and runs the changes to one entity one at a time.

```cpp
struct [[=cbot::entity("users"), =cbot::cache(100'000), =cbot::write_behind(5s)]] user {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  int points = 0;
};

auto& users = c.manager<user>();
co_await users.insert(user{.id = 7, .name = "Ann"});        // false if the key exists
co_await users.update(7, [](user& u) { u.points += 5; });   // on a copy: storage first, then the cache
auto u = co_await users.get(7);                             // a copy; a cache hit does no I/O
```

Each of these has a runnable example in [examples/](examples/README.md) and a guide in [docs/](docs/entry-point.md).

## Building

Requirements: Linux, **GCC 16** (C++26 static reflection, modules, `import std`), CMake 4.0+, Ninja,
OpenSSL 3 and SQLite 3. Optional: libpq (PostgreSQL), MariaDB Connector/C (MySQL), Mbed TLS or wolfSSL
instead of OpenSSL. yyjson comes as a git submodule: clone with `--recursive`, or `git submodule update --init`. For the
wolfSSL backend, install wolfSSL or set `CBOT_WOLFSSL_SOURCE` to a wolfSSL source tree.

```sh
cmake --preset openssl            # also: openssl-asan, openssl-tsan, openssl-hardened, openssl-release
cmake --build --preset openssl
ctest --preset openssl
```

A bot uses the library with `add_subdirectory(<path to cbot>)` (or as a git submodule). Guides: [entry point](docs/entry-point.md), [services](docs/services.md),
[managers](docs/managers.md), [storage providers](docs/storage-providers.md).

Working on the library itself: [docs/dev/build.md](docs/dev/build.md) (presets, tests, benchmarks),
[docs/dev/gotchas.md](docs/dev/gotchas.md) (GCC 16 traps) and [AGENTS.md](AGENTS.md).

## Projects used

Libraries:

| Project | Used for | License |
|---|---|---|
| [yyjson](https://github.com/ibireme/yyjson) (submodule) | JSON parsing and writing | MIT |
| [OpenSSL](https://www.openssl.org/) | TLS (default backend) | Apache-2.0 |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [wolfSSL](https://github.com/wolfSSL/wolfssl) | TLS, optional backends | Apache-2.0 or GPL-2.0+; GPLv3 or commercial |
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
