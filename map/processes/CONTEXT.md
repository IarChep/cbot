# processes - the movements that run

One card per movement that actually runs, copied from `../_templates/process.md`. Each lists what it
consumes and produces (object cards) and cites its steps.

| Process | Movement |
|---|---|
| [update-turn](update-turn.md) | an update from Telegram to a handler and back |
| [dialog](dialog.md) | `ask()`: park, answer, retry, cancel |
| [start-stop](start-stop.md) | `cbot::bot::run()`: storage, getMe, modules, jobs, intake; then the reverse |
| [job-fire](job-fire.md) | a stored job comes due and runs its handler |
| [manager-update](manager-update.md) | `manager<T>::update(k, f)` |
| [storage-write](storage-write.md) | a collection write down to the provider |
| [botapi-codegen](botapi-codegen.md) | the Bot API spec to `src/tg/gen/` |

## Check
`python -I _tools/links.py --skip deps` from the repo root: every `consumes` / `produces` resolves.
