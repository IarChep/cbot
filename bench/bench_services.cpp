// Plan 4e task 7: what services and callbacks cost, next to their baselines of the same run.
//   bench_services [n]   service_call_local vs a direct call; remote_call (4 shards, 1 -> 0) vs
//                        on_shard; from_callback from a foreign thread vs offload
import std;
import cbot;

using namespace cbot;
using clock_type = std::chrono::steady_clock;

namespace bns {
struct [[=cbot::service("bsvc")]] bsvc {
  long n = 0;
  long f(long d) { return n += d; }
};
struct [[=cbot::service("bsingle"), =cbot::single]] bsingle {
  long n = 0;
  long f(long d) { return n += d; }
};
}  // namespace bns

namespace {

double ns_per(clock_type::time_point a, clock_type::time_point b, long n) {
  return std::chrono::duration<double, std::nano>(b - a).count() / double(n);
}

// A thread with a job queue: the "library" whose callbacks come from another thread.
class worker {
 public:
  worker() {
    t_ = std::thread([this] {
      std::unique_lock l(m_);
      for (;;) {
        cv_.wait(l, [this] { return closing_ || !q_.empty(); });
        if (q_.empty()) return;
        auto job = std::move(q_.front());
        q_.pop_front();
        l.unlock();
        job();
        l.lock();
      }
    });
  }
  ~worker() {
    {
      std::lock_guard l(m_);
      closing_ = true;
    }
    cv_.notify_one();
    t_.join();
  }
  void push(std::function<void()> f) {
    {
      std::lock_guard l(m_);
      q_.push_back(std::move(f));
    }
    cv_.notify_one();
  }

 private:
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> q_;
  bool closing_ = false;
  std::thread t_;
};

void local_bench(long n) {
  event_loop loop;
  modules::shard_set<^^bns> set(modules::shard_env{});
  bns::bsvc direct;
  long sum = 0;
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) {
    sum += direct.f(1);
    asm volatile("" : : "r"(&direct) : "memory");
  }
  auto t1 = clock_type::now();
  for (long i = 0; i < n; ++i) {
    sum += cbot::service<bns::bsvc>().f(1);
    asm volatile("" : : : "memory");
  }
  auto t2 = clock_type::now();
  std::println("direct_call          {:6.2f} ns", ns_per(t0, t1, n));
  std::println("service_call_local   {:6.2f} ns  (checksum {})", ns_per(t1, t2, n), sum % 7);
}

task<void> callback_bench(long n) {
  worker w;
  long sum = 0;
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) sum += co_await offload([] { return 1L; });
  auto t1 = clock_type::now();
  for (long i = 0; i < n; ++i)
    sum += co_await from_callback<long>([&w](resume_fn<long> r) { w.push([r] { (void)r(1); }); });
  auto t2 = clock_type::now();
  std::println("offload              {:6.0f} ns", ns_per(t0, t1, n));
  std::println("from_callback_thread {:6.0f} ns  (checksum {})", ns_per(t1, t2, n), sum % 7);
}

task<void> remote_bench(long n) {
  long sum = 0;
  auto t0 = clock_type::now();
  for (long i = 0; i < n; ++i) sum += co_await on_shard(0, [](long v) { return v + 1; }, i);
  auto t1 = clock_type::now();
  remote<bns::bsingle> r;
  for (long i = 0; i < n; ++i) sum += co_await r.call(&bns::bsingle::f, 1L);
  auto t2 = clock_type::now();
  std::println("on_shard             {:6.0f} ns", ns_per(t0, t1, n));
  std::println("remote_call          {:6.0f} ns  (checksum {})", ns_per(t1, t2, n), sum % 7);
}

}  // namespace

int main(int argc, char** argv) {
  long n = argc > 1 ? std::atol(argv[1]) : 100'000;
  local_bench(n * 100);
  {
    event_loop loop;
    loop.run(callback_bench(n));
  }
  std::atomic<int> made{0};
  std::atomic<bool> done{false};
  shards rt({.threads = 4});
  rt.run<void>([&](std::size_t i) -> task<void> {
    modules::shard_set<^^bns> set(modules::shard_env{.shard = i});
    made.fetch_add(1);
    while (made.load() < 4) co_await sleep(std::chrono::milliseconds(1));
    if (i == 1) {
      co_await remote_bench(n);
      done.store(true);
    } else {
      while (!done.load()) co_await sleep(std::chrono::milliseconds(1));
    }
  });
  return 0;
}
