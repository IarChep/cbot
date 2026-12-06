# Build, test and benchmark

How to build, test and measure the library. Run everything from the library's root. A workspace that
holds this library as `lib/` may add notes about its own machine (disks, mounts).

## Build & test

```bash
cmake --preset openssl && cmake --build --preset openssl -j12 && ctest --preset openssl -j12
```

- Presets: `openssl` (debug), `openssl-asan` (ASan + UBSan), `openssl-tsan`, `openssl-hardened`,
  `openssl-release`, `openssl-release-lto`; `mbedtls`, `wolfssl` (other TLS backends); `schannel`
  (Windows only).
- ctest labels: `examples` (`examples/`), `shards` (the `_n4` twins: the same test on four shards),
  `chaos` (seeded random order of ready coroutines, debug builds), `compile_fail`, `network` (needs the
  internet: exclude with `-LE network`), `postgres` / `mysql` (need a server: see the tests).
- "Does not compile" tests: `cbot_compile_fail(<name> EXPECT <regex>)` in `CMakeLists.txt`
  (`tests/compile_fail/<name>.cpp`, built by its ctest entry; `ctest -L compile_fail`).
- The examples' bots are built on request (`--target example_<name>`); ctest builds only their tests.
- A file can take a minute to compile; that is not a hang. A cc1plus peaks at ~0.85 GB: `-j12` suits
  a debug build on 12 cores and 13 GB, `-j8` a sanitizer build. Do not run two big builds at once, and
  never two builds in one build directory.
- ninja 1.13.2 sometimes aborts after an edit of a module interface
  (`RefreshDyndepDependents ... Assertion ... failed`). `tools/build.sh <preset> [args]` configures
  again and retries; or run `cmake --preset <preset>` yourself and build again.
- CMake may print «Disagreement of the location of the 'std' module»: harmless.
- Acceptance of a change: ctest green in `openssl`, `openssl-asan`, `openssl-tsan` and
  `openssl-hardened` (with the `_n4` and `_chaos` variants), and zero sanitizer reports.

## Benchmarks and profiling

- `bench/bench_*` targets (not in ctest); `bench/compare/` holds the Tokio and Go counterparts.
- Numbers from different sessions are not comparable (machine load, CPU governor). Take every
  before/after in one sitting with interleaved runs, and record `uptime`.
- `bench_dispatch` is also sensitive to glibc's dynamic mmap threshold: a «regression» that disappears
  under `GLIBC_TUNABLES=glibc.malloc.trim_threshold=4294967295:glibc.malloc.mmap_threshold=4294967295`
  is allocator noise, not code.
- Benches take `CBOT_BENCH_KIND=button` to run one kind.
- With `perf_event_paranoid=2`, profile user space only: `perf stat -e instructions:u`,
  `perf record -e cycles:u -c 100000` (a period: `-F` fails), call graphs with
  `--call-graph dwarf --user-callchains`.
