# lib/map - a walkable map of the cbot library

What the library's nouns are, how updates and data move through them, and what else moves when you
touch one. The source in `../src/` is the truth: every card cites it, and a card that disagrees with
the code is wrong. How to walk it and the name collisions: [CONTEXT.md](CONTEXT.md).

## Where things live

| Path | What |
|---|---|
| [objects/](objects/CONTEXT.md) | one card per noun (type or module), in nine clusters, each with a generated `_index.md` |
| [processes/](processes/CONTEXT.md) | the movements that run: an update's turn, a dialog, start and stop, a job, a manager update, a storage write, Bot API codegen |
| [effects/](effects/CONTEXT.md) | before a change: which cards to open |
| `_meta/schema.md` | the closed node types and their frontmatter |
| `_templates/` | `object.md`, `process.md`: copy, never start blank |

## Route by question

| If | Open |
|---|---|
| "what is X, where does it live" | `objects/<cluster>/_index.md`, then the card |
| "how does an update / a dialog / a job get handled" | the process card |
| "I am changing X: what else moves" | [effects/CONTEXT.md](effects/CONTEXT.md) |

Regenerate a cluster's index after editing cards: `python -I _tools/index.py lib/map/objects/<cluster>`
(from the repo root). Check links: `python -I _tools/links.py`.
