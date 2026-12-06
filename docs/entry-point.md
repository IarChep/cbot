# The entry point: `cbot::bot<^^roots>`

A bot is the modules, services and entities the scan finds under its roots, started by one class with
explicit steps (design: part B of `docs/superpowers/specs/2026-12-05-cbot-phase5-i18n-entry-modules-only-design.md`,
plan `docs/superpowers/plans/2026-12-05-cbot-phase5a-entry-modules-only.md`).

```cpp
import std;
import cbot;
import shop;  // the bot's own modules, services and entities

struct cli { std::string config = "config.json"; bool dry_run = false; };
cli parse_cli(int argc, char** argv);                    // the bot's own: the library takes no argv

int main(int argc, char** argv) try {
  cli args = parse_cli(argc, argv);
  cbot::config cfg = cbot::load_config(args.config);     // 1. the library's settings
  if (args.dry_run) cfg.storage = std::string("memory"); //    an edit in code is a field
  cbot::bot<^^shop, ^^cbot::antiflood> bot(std::move(cfg)); // 2. the bot: checked at compile time, nothing runs yet
  bot.provide(args);                                     // 3. the bot's own objects: const cli& in constructors
  return bot.run();                                      // 4. until Ctrl+C: 0 = clean stop, 1 = error (logged)
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
// short: int main() { return cbot::bot<^^shop>(cbot::load_config()).run(); }
```

The literature bot's `bot/src/main.cpp` has this shape.

## The steps

1. **`cbot::config`** is a plain struct. `load_config(path = "config.json")` reads the file, applies the
   environment overrides `CBOT__A__B` and checks it; mistakes come as one `config_error` listing all of
   them with their paths. There is no other way to change settings: edit a field.
2. **`cbot::bot<Roots...>`** checks at compile time what the scan found (module and service names,
   command, button and state clashes, dependency cycles, handler signatures) and registers the storage
   providers and collection implementations it found. The constructor starts nothing and opens no
   connection. A root is a namespace (`^^shop`), a module class, or `cbot::expect_modules(n)`. The
   library's own modules are roots too: `^^cbot::antiflood`.
3. **`provide(obj)`**: a copyable object of any type. A module or service whose constructor takes
   `const T&` (or `T&`) gets it; every shard has its own copy, made in the shard's thread. A type a
   constructor asks for that nobody gave is a start error naming the owner and the type. Call it before
   `run()`.
4. **`run()`** runs the bot until Ctrl+C and returns the exit code.

`cbot::bot` has no public base: the runtime (event loop, HTTP, storage, polling) is internal.

## What `run()` does, in order

Written once, in `detail::runtime::run` and `serve_shard` (`lib/src/app/bot.cpp`):

1. checks the config; sets the log level, the button alphabet and secret; checks the storage URL schemes;
   logs what the scan found (`found 12 module(s) ...; 3 service(s) ...`);
2. starts the shards (threads, `"threads"` in the config); on **every shard**, in its thread:
   1. HTTP client and Bot API;
   2. storage: every role of the config; the library's collections (FSM, user and chat data, buttons,
      jobs, dialog marks); the managers;
   3. shard 0 only: `getMe`, the library's commands (`cancel_command`, `help_command`); then the other
      shards go on;
   4. the shard's job scheduler;
   5. entities opened (a schema error stops the start), then services made and modules made (dependencies
      first), each service's `start()` and its `run()` spawned, the modules' `start()`;
   6. shard 0 only: the command menu (`setMyCommands`, without switched-off modules);
   7. the dispatcher;
3. shard 0, once every shard is ready: stored jobs resumed (overdue ones run now, each on its shard),
   dialogs the last run left reported to their `on_dialog_interrupted` hooks, then updates taken
   (polling or webhook, `"mode"` in the config) and routed to the shard of their chat.

**Ctrl+C**: updates stop coming; every shard finishes its running handlers (up to 10 s, then they are
cancelled), cancels its jobs, stops its modules (`stop()`, reverse order), cancels the services' `run()`,
stops the services, flushes and closes its managers, then its storage. Shard 0 stops last, so a
`[[=cbot::single]]` service still answers the other shards while they stop. A second Ctrl+C stops every
shard at once.

Work at start and at stop belongs to a service's `start()` and `stop()` (`docs/services.md`); SQL
migrations too:

```cpp
struct [[=cbot::service("schema")]] schema {
  cbot::storage::database& db;
  explicit schema(cbot::storage::database& d) : db(d) {}
  cbot::task<> start() {
    co_await db.migrate({"CREATE TABLE notes (id INTEGER PRIMARY KEY, text TEXT)",
                         "ALTER TABLE notes ADD COLUMN at INTEGER"});  // only ever append steps
  }
};
```

## Handlers for the whole bot: `cbot::everywhere`

A module's `on::middleware` and `on::error` cover its own handlers. With `cbot::everywhere` they cover
every handler of the bot, and the answers to `ask()`:

```cpp
struct [[=cbot::module("stats")]] stats {
  [[=cbot::on::middleware(cbot::everywhere)]] cbot::task<> count(cbot::context& c, cbot::next n);
  [[=cbot::on::error(cbot::everywhere)]] cbot::task<> oops(cbot::context& c, std::exception_ptr e);
};
```

- Several `middleware(everywhere)` run in module order (`priority`, then name); a module's own
  middleware runs inside them, around its handler. A middleware that does not call `next()` stops the
  update.
- One `error(everywhere)` per bot (two are a compile error). A handler's failure goes to its module's
  own `on::error`, else to `error(everywhere)`, else to the log. A handler stopped for running out of
  time (`handler_timeout_s`) with no `error(everywhere)` also gets a "something went wrong" reply. A
  failure inside `error(everywhere)` goes to the log.

## Jobs

A job is a struct, stored in the collection `jobs` (it survives a restart) and handled by the one
module method marked `[[=cbot::on::job]]` for its type:

```cpp
struct reminder {
  [[=cbot::shard_key{}]] std::int64_t chat = 0;  // runs on the shard of this chat
  std::string text;
};
struct [[=cbot::module("remind")]] remind {
  [[=cbot::on::command("remind")]] cbot::task<> set(cbot::context& c, int minutes, std::string text) {
    co_await c.jobs().after(std::chrono::minutes(minutes), reminder{c.chat_id(), text});
  }
  [[=cbot::on::job]] cbot::task<> fire(cbot::job_context& j, reminder r) {
    (void)co_await j.api().send_message({.chat_id = r.chat, .text = r.text});
  }
};
```

- `c.jobs().after(delay, job)` / `at(time, job)` return the job's id; `cancel(id)`. A type with no
  `on::job` handler is refused when it is scheduled (`cbot::error`), not lost when it is due. Two
  handlers for one type are a compile error.
- `job_context` has `api()`, `db()`, `manager<E>()`, `jobs()`, `shard()` (a job has no chat or user).
- A service schedules through its constructor: `cbot::jobs_t&` is the shard's scheduler.
- At least once: the record is removed after the handler ran; a handler that throws is logged and its
  record removed.
- Repeating work is a service's `run()`: `every(interval)`, or `daily(utc_time_of_day)` for fixed times:

```cpp
cbot::task<> digest::run() {
  auto ticks = cbot::daily(std::chrono::hours(9));  // 09:00 UTC every day
  while (co_await ticks.next()) co_await send_digest();
}
```

## Tests

`cbot::testing::harness<^^shop>` takes the steps of `run()` without the network: shards, storage,
entities, services, modules, `/help`. The test's own objects go to its constructor, as `provide`:

```cpp
cbot::testing::harness<^^shop> t({.threads = 4}, cli{.dry_run = true});
t.user(1).send("/catalog");
expect(t.replied("Books"));
```
