# docs/superpowers - the design pipeline of the library

One job: carry each phase of cbot from an idea to accepted code, one checked file at a time.
It lives in the library (`lib/docs/superpowers/` from the development workspace): the superpowers skills
default to `docs/superpowers/` at the repository root, so give them this path.

| Stage | Folder | Skill | Ends at |
|---|---|---|---|
| 1 spec | `specs/` | superpowers:brainstorming | the user approves; «Решения пользователя» are settled |
| 2 plan | `plans/` | superpowers:writing-plans | the user accepts the executor's decisions |
| 3 execute | the plan file | superpowers:executing-plans, inline | each task: tests green, box ticked, commit |
| 4 accept | the plan file | — | acceptance gate below, `chore(<plan>): acceptance` commit |
| 5 review | `reviews/` | — (optional) | findings fixed or ruled on |

## Inputs
- Working (this run): `specs/_index.md`, `plans/_index.md` (the files whose status is `active` or `next`)
- Reference (every run): `../dev/build.md`
- Reference (every run): `../dev/gotchas.md`
- Reference (every run): `../dev/design-facts.md`

Do NOT load: finished plans (`status: done`) beyond the one the new plan builds on; the session
transcripts in `_archive/`.

## Process
1. A spec's «Решения пользователя» are settled: never re-ask them. «Решения, принятые мной» are the
   ones the user checks.
2. Write each plan from the real interfaces of the code before it, executable by a fresh session.
   Measure a hypothesis before building on it. Prose in Russian, code in English.
3. Execute inline (never subagents): tick `- [ ]` in the plan and commit it with the code; rulings,
   deviations and measurements go to the plan's «Журнал» at its end. Per task, build only the
   affected targets; a full build + ctest per stage.
4. On acceptance: set the plan's `status: done`, mark the stage done in the spec's «Порядок работ»,
   update the next file's status, then run
   `python -I _tools/index.py lib/docs/superpowers/specs lib/docs/superpowers/plans lib/docs/superpowers/reviews`
   (from the development workspace, which holds `_tools/`).

## Outputs
- `specs/YYYY-MM-DD-cbot-<topic>-design.md`, `plans/YYYY-MM-DD-cbot-<topic>.md`,
  `reviews/YYYY-MM-DD-cbot-<topic>-review.md`, each opening with frontmatter:
  `description:` (one line, what it settled) and `status:` (`next` | `active` | `done` | `superseded`).

## Check
Acceptance gate (spec H.6): `lib` ctest green in `openssl`, `openssl-asan`, `openssl-tsan` and
`openssl-hardened` (with the `_n4` and `_chaos` variants), zero sanitizer reports; the demo bot builds
and its ctest is green. Speed claims: before/after in one sitting (`../dev/build.md`). A reviewer
re-fetches every cited source and measures disputed claims.
