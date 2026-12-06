---
type: process
status: verified
verified: 2026-12-06 @ 10de1eb
consumes: [../objects/dispatch/dialog.md, ../objects/dispatch/dispatcher.md]
produces: [../objects/dispatch/handler-context.md, ../objects/storage/collection.md]
description: ask(), park the session, take the next update as the answer, retry, cancel
---

# dialog

A handler calls `ask()`; its session parks; the next update of that (chat, user) either answers it,
gets a retry, or ends it.

## Input → Movement → Output

Input: a handler's `c.ask<T>(question)`. Movement: send the question, write the dialog mark (first
`ask()` only), park under (chat, user), classify the next update. Output: the answer as T, or
`dialog_cancelled` thrown into the handler.

## Why this shape

A dialog is a suspended coroutine, so a flow reads top to bottom. Only what the ask can take is an
answer: a press of another button type, or a registered command, is the user going elsewhere.

## Steps

1. `context::ask` refuses inside a transaction, sends the question, then loops on `dialog_hooks::next_update(&takes_press<T>)` (`src/bot/context.cppm`).
2. `session::next_update` (`src/bot/dispatcher.cpp`): the first time writes the dialog mark (`mark()` `:103`), parks in `waiters_`, stops the handler's clock, waits for `resume` or `dialog_timeout`.
3. The next update of that (chat, user) reaches `dispatcher::handle` (`:192`): a registered command, or a press `takes_press` refuses, cancels the session and runs through `start` as a new update; otherwise root middleware, then `answer` (`:222`): `/cancel` cancels with a reply, else the session resumes with the update.
4. `answer_of<T>` parses it: a value passing `check` returns; else the retry text and back to 2.
5. The handler ends (answered, cancelled, timed out, failed): the mark is deleted, unless the bot is stopping (reported next start: `report_interrupted_dialogs` `:244`).

## If you change this

- **Hits:** every bot's dialogs (the literature bot's signup, reviews, grading, season); `test_dialog`
- **Does not hit:** FSM state rules ([fsm](../objects/dispatch/fsm.md))

## Surfaces

| Surface | Role |
|---|---|
| users | answer, `/cancel`, press elsewhere |

## See

- Objects: [dialog](../objects/dispatch/dialog.md)
- Source: `src/bot/dispatcher.cpp`, `src/bot/context.cppm`
