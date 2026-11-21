# cbot against Tokio and Go

The rows of `lib/bench/bench_core.cpp`, written the idiomatic way in Rust/Tokio (`rust/`) and Go (`go/`),
plus a standalone prototype of cancellation by exception vs by "stopped" (`stopped/`).
Results and analysis: `docs/superpowers/reviews/2026-11-20-cbot-vs-tokio-go.md`.

    # cbot
    cmake --build --preset openssl-release --target bench_core && taskset -c 3,5 build/openssl-release/bench/bench_core
    # Tokio (current_thread runtimes; build dir off the root disk). Build with `--features io` too:
    # without tokio/net there is no I/O driver and a parked runtime sleeps on a futex, not in
    # epoll_wait as any networked program (and every cbot shard) does.
    cd bench/compare/rust && CARGO_TARGET_DIR=/mnt/pmb/cbot-build/compare/rust-target cargo build --release
    CARGO_TARGET_DIR=/mnt/pmb/cbot-build/compare/rust-target-io cargo build --release --features io
    taskset -c 3,5 /mnt/pmb/cbot-build/compare/rust-target/release/bench_tokio
    taskset -c 3,5 /mnt/pmb/cbot-build/compare/rust-target-io/release/bench_tokio
    # Go (GOMAXPROCS=1 for single-thread rows, 2 / locked threads for the cross-thread rows)
    cd bench/compare/go && GOCACHE=/mnt/pmb/cbot-build/compare/go-cache go build -o /mnt/pmb/cbot-build/compare/bench_go .
    taskset -c 3,5 /mnt/pmb/cbot-build/compare/bench_go
    # exceptions vs stopped
    g++ -std=c++26 -O2 bench/compare/stopped/stopped.cpp -o /tmp/stopped && taskset -c 3 /tmp/stopped

CPUs 3 and 5 are two different physical cores on the development machine (`lscpu -e=CPU,CORE`).
