// The rows of lib/bench/bench_core.cpp on Tokio, for comparison. One current_thread runtime per
// thread (as cbot: one loop per shard); the cross-thread row uses two runtimes on two threads.
//   cargo run --release -- [scale]
use std::time::{Duration, Instant};
use tokio::sync::{mpsc, oneshot, Mutex, Notify};
use tokio::task::JoinSet;

fn report(what: &str, n: u64, t0: Instant) {
    let ns = t0.elapsed().as_nanos() as f64 / n as f64;
    println!("{:<34} {:>10} ops  {:>9.1} ns/op", what, n, ns);
}

fn rt() -> tokio::runtime::Runtime {
    tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap()
}

async fn noop() {}

fn main() {
    let scale: u64 = std::env::args().nth(1).map(|s| s.parse().unwrap()).unwrap_or(1);

    let n = 1_000_000 * scale;
    rt().block_on(async {
        let t0 = Instant::now();
        let mut set = JoinSet::new();
        for _ in 0..n { set.spawn(noop()); }
        while set.join_next().await.is_some() {}
        report("spawn: 1e6 alive at once", n, t0);
    });

    rt().block_on(async {  // without JoinSet (its bookkeeping costs ~20%)
        let t0 = Instant::now();
        let mut hs = Vec::with_capacity(n as usize);
        for _ in 0..n { hs.push(tokio::spawn(noop())); }
        for h in hs { h.await.unwrap(); }
        report("spawn: 1e6 alive (JoinHandle)", n, t0);
    });

    rt().block_on(async {
        let t0 = Instant::now();
        let mut i = 0;
        while i < n {
            let mut set = JoinSet::new();
            for _ in 0..64 { set.spawn(noop()); }
            while set.join_next().await.is_some() {}
            i += 64;
        }
        report("spawn: batches of 64", n, t0);
    });

    rt().block_on(async {
        let a = std::sync::Arc::new(Notify::new());
        let b = std::sync::Arc::new(Notify::new());
        let half = n / 2;
        let t0 = Instant::now();
        let (a2, b2) = (a.clone(), b.clone());
        let p1 = tokio::spawn(async move { for _ in 0..half { a2.notified().await; b2.notify_one(); } });
        let (a3, b3) = (a.clone(), b.clone());
        let p2 = tokio::spawn(async move { for _ in 0..half { b3.notified().await; a3.notify_one(); } });
        a.notify_one();
        p1.await.unwrap();
        p2.await.unwrap();
        report("event ping-pong (per hand-off)", n, t0);
    });

    rt().block_on(async {
        let (tx, mut rx) = mpsc::channel::<u64>(64);
        let t0 = Instant::now();
        let prod = tokio::spawn(async move { for i in 0..n { tx.send(i).await.unwrap(); } });
        let mut sum = 0u64;
        while let Some(v) = rx.recv().await { sum += v; }
        prod.await.unwrap();
        assert_eq!(sum, n * (n - 1) / 2);
        report("channel<u64>(64) send+recv", n, t0);
    });

    let nt = 200_000 * scale;
    rt().block_on(async {
        let t0 = Instant::now();
        let mut set = JoinSet::new();
        for _ in 0..nt { set.spawn(tokio::time::sleep(Duration::from_secs(3600))); }
        tokio::time::sleep(Duration::from_millis(1)).await;
        set.abort_all();
        while set.join_next().await.is_some() {}
        report("timer: sleep + cancel", nt, t0);
    });

    rt().block_on(async {
        let t0 = Instant::now();
        let mut set = JoinSet::new();
        for _ in 0..nt { set.spawn(tokio::time::sleep(Duration::from_millis(1))); }
        while set.join_next().await.is_some() {}
        report("timer: sleep 1 ms, fires", nt, t0);
    });

    rt().block_on(async {
        let t0 = Instant::now();
        let mut sum = 0u64;
        for _ in 0..nt {
            sum += tokio::time::timeout(Duration::from_secs(3600), async { 1u64 }).await.unwrap();
        }
        assert_eq!(sum, nt);
        report("timeout(1h, ready value)", nt, t0);
    });

    let nm = 10_000_000 * scale;
    rt().block_on(async {
        let m = Mutex::new(0u64);
        let t0 = Instant::now();
        for _ in 0..nm { *m.lock().await += 1; }
        report("async mutex lock+unlock", nm, t0);
    });

    // two threads, one runtime each (as two cbot shards): request + reply
    let nr = 200_000 * scale;
    let (req_tx, mut req_rx) = mpsc::unbounded_channel::<(u64, oneshot::Sender<u64>)>();
    let server = std::thread::spawn(move || {
        rt().block_on(async move {
            while let Some((v, reply)) = req_rx.recv().await { let _ = reply.send(v + 1); }
        })
    });
    rt().block_on(async {
        let t0 = Instant::now();
        let mut sum = 0u64;
        for k in 0..nr {
            let (tx, rx) = oneshot::channel();
            req_tx.send((k, tx)).unwrap();
            sum += rx.await.unwrap();
        }
        report("cross-thread round trip (2 rt)", nr, t0);
        assert!(sum > 0);
    });
    drop(req_tx);
    server.join().unwrap();
}
