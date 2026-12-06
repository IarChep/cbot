# Gotchas: GCC 16 and this repository

Traps that cost a rebuild or a whole-file diff. Loaded in every Claude Code session through
`CLAUDE.md` (here and in a workspace that has this library as `lib/`); read before editing any C++ or
a tracked text file. Paths are relative to the library's root.

## Compiler (GCC 16)

- Coroutine bodies must live in implementation units (`.cpp`), not module interfaces. Otherwise you
  get "Bad file data". Named coroutine templates in interfaces work; lambda coroutines there do not.
- Braced temporaries in looping coroutines cause an ICE. Use named variables instead.
- An annotation may not hold a pointer to a string literal; a `const char*` from
  `std::define_static_string` works and reads back from an `info` (probe `tools/probes/phase4b/modname.cpp`).
- Reflection cannot see lambda captures.
- ASan and TSan disable tail calls, so deep `co_await` chains overflow the stack under sanitizers.
- TSan does not see the happens-before of `std::latch`/`std::barrier` waits in libstdc++ 16 when the
  waiter sleeps (a proxy wait inside the uninstrumented libstdc++.so): data published only through
  them is reported as a race under load. Publish through a mutex/condition variable or atomics too
  (`visible_latch` in `src/testing/fake_bot.cpp`).
- A member function defined inside a non-template class in a module interface is not inline
  (P1779), and GCC 16 will not inline it into importers even at `-O2`. Write `inline` explicitly on
  hot members. `-fmodule-implicit-inline` has no effect in GCC 16.2 (probed). A small hot function
  defined in a `.cpp` is not inlined either: give it an `inline` body in the interface (a `thread_local`
  it reads: `extern constinit thread_local` with module linkage, as `t_current`/`t_shard`). Measured
  2026-12-05: after that, LTO (`-DCBOT_LTO=ON`, preset `openssl-release-lto`, off by default) gains up to
  ~5 % instructions on core and managers, ~0 on a whole update, and some rows get slower — headers
  instead of modules would gain no more than `inline` does.
- Build switches reach module code as constants of the generated module `cbot.core.build_config`
  (`src/core/build_config.cppm.in`, configured by `CMakeLists.txt`), never as a `-D` on an
  interface (that breaks the std BMI CRC).
- A `pre()` on a template (a function template, or a member of a class template) exported from a
  module is not checked in the importer; on a non-template it is. In templates use `contract_assert`
  in the body (probe `tools/probes/phase4/ctrtmpl`).
- A `co_await` inside an operand of `&&`, `||` or `?:` is evaluated eagerly, and may run before the
  left operand, when the expression is a function argument (`expect(co_await a && co_await b)`) or a
  `co_return` operand (GCC PR 101027). A variable initializer or an `if`/`while` condition is
  correct. Elsewhere, await into a named variable first (probe
  `tools/probes/phase4c/await_shortcircuit`).
- Outside a template, a `requires` expression whose requirement fails is a hard error, not `false`:
  test "does not compile" through a concept.
- `x != ^^void && y` parses as a reflection of the type `void&&`: parenthesize a comparison with `^^T`
  that a `&&` or `&` follows (`(x != ^^void) && y`).

## Repo

- About 30 tracked files use CRLF line endings (for example `src/json/json.cppm` and
  `src/storage/database.cppm`). Scripted edits must keep them: in Python, read and write in binary
  mode, or use the Edit tool. Otherwise the whole file shows up as changed.
