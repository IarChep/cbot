# cbot examples

Short bots, each showing one feature of cbot, and a showcase bot made of all of them. Read them in
order: each one is a module of one or two screens (`<name>/<name>.cppm`), with its coroutine bodies in
`<name>/<name>.cpp`, a `main.cpp` of a few lines and a test.

## Build and run

From the root of the library (`lib/` when it is a submodule of your bot):

```sh
cmake --preset openssl
cmake --build --preset openssl --target example_hello        # or example_showcase, ...
CBOT_TOKEN=<your bot token> build/openssl/examples/example_hello
```

Get a token from [@BotFather](https://t.me/BotFather). One test token is enough for every example. No
config file is needed: without `config.json` the library takes its defaults when `CBOT_TOKEN` is set,
and stores its data in `cbot.db` (SQLite) in the working directory. Stop the bot with Ctrl+C.

Each example also runs without Telegram: `ctest --preset openssl -L examples`. Every
`<name>/test_<name>.cpp` is a second example: how to test your own bot with `cbot::testing::harness`.

## The examples

| # | Directory | Feature | Try |
|---|---|---|---|
| 1 | `hello` | a bot of one module: commands, a reply as a returned string, typed arguments, `/help` | `/hello`, `/add 2 3` |
| 2 | `dialogs` | `ask<T>`: a dialog written top to bottom, checks and retries, `choose`, `/cancel` | `/signup` |
| 3 | `buttons` | buttons whose data is a struct, routed by type; signed buttons | `/counter` |
| 4 | `states` | stored states (FSM) that survive a restart | `/order` |
| 5 | `storage` | per-user data; an entity and its manager | `/city`, `/note`, `/notes` |
| 6 | `jobs` | persistent jobs | `/remind 1 tea` |
| 7 | `services` | services: a shared object, background `run()`, calls across shards | `/visit`, `/stats` |
| 8 | `guards` | guards, middleware, error handlers, module config, antiflood | `/admin`, `/boom` |
| 9 | `texts` | module texts checked at compile time | `/greet` |
| — | `showcase` | all of the above in one bot, with a menu | `/start` |

`/start` belongs to the showcase only: an example on its own starts with its commands (`/help` lists them).
