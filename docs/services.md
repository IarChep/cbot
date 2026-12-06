# Services

A service is a part of a bot that is not a handler: background work (`run()`), shared state, a client
of an outside system — with methods the modules call. Like a module it is a plain class marked by an
annotation, found by the scan of `cbot::bot<^^ns>` and given its dependencies through its constructor;
nothing is registered by hand (design: spec part G of
`docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`, plan `docs/superpowers/plans/2026-12-05-cbot-phase4e-services.md`).

```cpp
struct [[=cbot::service("mailer")]] mailer {
  struct config { int batch = 50; };                       // optional: "services": {"mailer": {...}}
  mailer(const config& cfg, cbot::manager<user>& users, cbot::tg::api& api);
  cbot::task<> start();                                    // optional: before the modules start
  cbot::task<> run();                                      // optional: spawned after start(), cancelled at stop
  cbot::task<> stop();                                     // optional: after the modules stopped
  cbot::task<> send_all(std::string text);                 // called by modules
};

struct [[=cbot::module("news")]] news {
  mailer& m;                                               // this shard's mailer
  explicit news(mailer& mm) : m(mm) {}
  ...
};
```

## One per shard, or one for the bot

- **By default a service has one instance per shard**, made in the shard's thread, like the modules.
  A module's `S&` parameter, and `cbot::service<S>()` anywhere in a handler, give this shard's instance
  (no lookup: a `thread_local` pointer). Its state is touched by one thread only: no locks.
- **`[[=cbot::single]]`**: one instance, on shard 0. Modules take `cbot::remote<S>&` (or make a
  `cbot::remote<S>{}` anywhere) and call its methods:

  ```cpp
  struct [[=cbot::service("visits"), =cbot::single]] visits {
    std::int64_t n = 0;
    std::int64_t hit() { return ++n; }
  };
  auto total = co_await guests.counter.call(&visits::hit);   // runs on shard 0, returns there
  ```

  `call(&S::method, args...)` sends the call to shard 0 (direct when already there). The methods run one
  after another in shard 0's loop, like any code there; a method may return `R`, `void` or `task<R>`.
  Arguments and the result cross threads, so they must be `shard_transferable`: owning values
  (`std::string`, structs of them), no views or pointers — a `std::string_view` argument is a compile
  error, copy it into a `std::string` at the call. A cross-shard call costs about one `on_shard` round trip.
- `S&` for a single service, or `remote<S>&` for a per-shard one, is a compile error with the hint.

## Rules (checked at compile time)

- a name of 1..32 characters of `[a-z0-9_]`, unique among the app's modules and services;
- no handlers (`cbot::on::...`): a class with handlers is a module;
- one constructor; it may take other services (no cycles), managers, storage roles, `tg::api&`,
  `storage::database&`, `cbot::jobs_t&` (the shard's job scheduler), `const S::config&` and what
  `bot.provide(obj)` gives (`const T&`) — **not a module**: services are made before the modules, so a
  module takes the service, not the other way round;
- `run()`, `start()`, `stop()` take no parameters and return `task<>`; `run()` takes no
  `std::stop_token`: stopping the bot cancels it (below);
- a mutable static member is an error (it would be shared by every shard).

Work at start and stop (SQL migrations, a client's connection) goes in `start()` / `stop()`; the order
of the whole start is in `docs/entry-point.md`. Jobs a service plans run in a module's `[[=cbot::on::job]]`
method (`docs/entry-point.md`, «Jobs»); repeating work is its `run()` with `every()` or `daily()`.

A service outside the scanned namespaces is pulled in when a module's or a service's constructor asks
for it. The bot logs what the scan found at start:
`found 4 module(s): counter, guests, math, signup; 2 service(s): squarer, visits (single); 1 entit(ies)`.

## Lifecycle

On every shard, in the shard's thread:

1. the services are made (dependencies first), then the modules;
2. each service's `start()`, then its `run()` is spawned; then the modules' `start()`;
3. updates are handled;
4. on stop: the modules' `stop()` (reverse order); then every `run()` is **cancelled** and waited for;
   then the services' `stop()` (reverse order); then modules and services are destroyed, before the
   managers close and the storage closes.

Shard 0 stops last, so a single service on shard 0 still answers the modules of other shards in their
`stop()`. On a hard stop (a second Ctrl+C) every shard stops at once: a call to a single service that is
already gone throws `cbot::error`.

`run()` is cancelled the way a handler is: it is stopped at its next suspension point and never
resumed. Cleanup that must still run (write a last state) goes through `cbot::detail::unstoppable`, with
the storage still open:

```cpp
cbot::task<> poller::run() {
  auto ticks = cbot::every(std::chrono::minutes(5));
  while (co_await ticks.next()) co_await poll_once();
}
```

## Callback APIs: `from_callback`

A library that reports results through a callback — often on its own thread — becomes an awaitable:

```cpp
long y = co_await cbot::from_callback<long>([&](cbot::resume_fn<long> resume) {
  lib.square_async(x, [resume](long v) { resume(v); });   // any thread
});
```

- `start(resume)` runs at once, on the waiter's thread. `resume(value)` (`resume()` for `void`) or
  `resume.fail(std::exception_ptr)` may be called from **any thread**; the waiter always goes on on its
  own shard's thread.
- `resume` is copyable. The first call wins; a later one returns `false`. It also returns `false` when
  the waiter was cancelled meanwhile or its loop (the bot) is gone: the value is dropped and nothing is
  touched — a callback that arrives after the bot stopped is safe.
- If every copy of `resume` is destroyed without a call (the library dropped the callback), the waiter
  gets `cbot::error("from_callback: the callback was dropped without being called")` instead of waiting
  forever (as Tokio's `oneshot` gives `RecvError`).
- The wait is cancellable: `cbot::timeout(5s, from_callback<...>(...))`, a cancelled handler, a stopping
  bot.

The literature bot's `docx` service (`bot/src/lit/docx.cppm/.cpp`, a `[[=cbot::single]]` service) runs
LibreOffice on its own worker thread through a plain C++ bridge (`bot/src/uno/`) and hands each result
back with `from_callback`.

## Other helpers (spec G.2)

`offload(f)` (blocking code on the pool, back on the shard), `sleep(d)`, `sleep_until(t)`,
`every(interval)`, `timeout(d, task)`, `when_all`, `when_any`, `scope`, `channel<T>`,
`async_generator<T>` — from `cbot.core`.
