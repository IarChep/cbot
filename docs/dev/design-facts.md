# Design facts

Settled facts of the library that no single file owns. Decisions and their history live in the specs
and plans of the development workspace.

## Cancellation model

A stopped coroutine is never resumed. The stop goes up the `parent` chain to the nearest
interception point (`stopped_as_optional`, a scope child, `loop.run`, `shards::run`, `scope::run`).
`catch (cancelled&)` inside coroutines does not fire; `cancelled` is thrown only by `loop.run` and
`shards::run`. Cleanup that must run while stopping: `detail::unstoppable(task)`.

## Bot API objects: `cbot::boxed<T>`

The generated Bot API types hold their optional struct fields in `boxed<T>`: an optional on the heap
at the size of a pointer. A Telegram update carries one of ~30 kinds, and keeping every one by value
made `tg::update` 274 KB.

## Virtual time

`harness_options::virtual_time` drives the loop's manual clock: `advance()` runs timer by timer and
waits in real time for blocking work (a SQLite statement on the offload pool), which takes no virtual
time. SQL storage purges expired rows every 60 s, each a real statement: advance days on it, not years.

## Evidence

The C++26 feature probes, the module-boundary reflection probe, the live Telegram callback_data test
and the sanitizer baseline: `tools/probes/phase4/README.md`.
