# Map schema - the closed node types

Two node types. Nothing else goes in `objects/` or `processes/`.

## object (a noun: a type or a module)

```yaml
type: object
cluster: core | transport | telegram | dispatch | modules | buttons | storage | managers | testing
universe: live | leftover | ghost
status: stub | verified | stale
verified: 2026-12-06 @ <commit>   # required with status: verified
entity: <path to the owning file, from lib/>
description: <one line for _index.md>
```

## process (a verb: a movement that actually runs)

```yaml
type: process
status: stub | verified | stale
verified: 2026-12-06 @ <commit>
consumes: [<links to object cards>]
produces: [<links to object cards>]
description: <one line>
```

## Rules

- `verified` needs a date, a commit and `path:line` citations. A card that cannot cite is `stub`.
- A citation is `src/<file>:<line>` relative to `lib/`; line numbers drift, the named symbol is what
  counts: grep it.
- **Hits / Does not hit** are first-order only. "Does not hit" names the obvious wrong neighbour.
- Universes: **live** in force; **leftover** still there, not the main path; **ghost** named, not wired.
