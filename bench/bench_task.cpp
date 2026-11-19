// Coroutine frame cost: create, run and destroy a task<int> that awaits one nested task.
//   bench_task [iterations]   (default 10'000'000; prints ns per outer task, 2 frames each)
import std;
import cbot.core;

using namespace cbot;

namespace {

task<int> inner(int v) { co_return v + 1; }

task<int> outer(int v) { co_return co_await inner(v); }

task<long> driver(long n) {
  long sum = 0;
  for (long i = 0; i < n; ++i) sum += co_await outer(int(i & 1023));
  co_return sum;
}

}  // namespace

int main(int argc, char** argv) {
  long n = argc > 1 ? std::atol(argv[1]) : 10'000'000;
  event_loop loop;
  auto t0 = std::chrono::steady_clock::now();
  long sum = loop.run(driver(n));
  auto dt = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
  std::println("tasks {}  {:.1f} ns/task  (checksum {})", n, dt / double(n), sum);
}
