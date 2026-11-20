// Cancellation of a suspended chain of d coroutines: by an exception rethrown at every level (cbot
// today) vs by a "stopped" signal (P2300 set_stopped / P3552 unhandled_stopped): walk up to the
// nearest handler, resume it without an exception; frames go when the handler drops the chain.
#include <chrono>
#include <coroutine>
#include <cstdio>
#include <exception>
#include <utility>

struct cancelled : std::exception {};

struct promise;
struct task {
  using promise_type = promise;
  std::coroutine_handle<promise> h;
  explicit task(std::coroutine_handle<promise> x) : h(x) {}
  task(task&& o) noexcept : h(std::exchange(o.h, {})) {}
  ~task() { if (h) h.destroy(); }
  bool await_ready() const noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<promise> parent) noexcept;
  void await_resume();
};

struct promise {
  std::coroutine_handle<> cont = std::noop_coroutine();
  promise* parent = nullptr;
  std::exception_ptr exc;
  bool* stop_flag = nullptr;  // set on the handler: where "stopped" lands
  task get_return_object() { return task(std::coroutine_handle<promise>::from_promise(*this)); }
  std::suspend_always initial_suspend() noexcept { return {}; }
  struct fin {
    bool await_ready() noexcept { return false; }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<promise> h) noexcept { return h.promise().cont; }
    void await_resume() noexcept {}
  };
  fin final_suspend() noexcept { return {}; }
  void unhandled_exception() { exc = std::current_exception(); }
  void return_void() {}
};

std::coroutine_handle<> task::await_suspend(std::coroutine_handle<promise> parent) noexcept {
  h.promise().cont = parent;
  h.promise().parent = &parent.promise();
  return h;
}
void task::await_resume() { if (h.promise().exc) std::rethrow_exception(h.promise().exc); }

// the leaf wait
std::coroutine_handle<promise> g_leaf;
bool g_throw = false;
struct wait_point {
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<promise> h) noexcept { g_leaf = h; }
  void await_resume() { if (g_throw) throw cancelled{}; }
};

task level(int d) {
  if (d == 0) co_await wait_point{};
  else co_await level(d - 1);
}

// The handler: catches cancelled, or receives "stopped" without an exception.
struct stoppable {
  task t;
  bool stopped = false;
  bool await_ready() noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<promise> parent) noexcept {
    t.h.promise().stop_flag = &stopped;  // the level right below the handler knows where to land
    return t.await_suspend(parent);
  }
  bool await_resume() { if (!stopped) t.await_resume(); return stopped; }
};

int g_result;
task root(int d) {
  try {
    bool s = co_await stoppable{level(d)};
    g_result = s ? 2 : 0;
  } catch (const cancelled&) {
    g_result = 1;
  }
}

// set_stopped: from the leaf, walk up to the level whose parent is the handler, flag it and resume
// the handler; the handler's task temporary then destroys the whole chain.
void stop_chain(std::coroutine_handle<promise> leaf) {
  promise* p = &leaf.promise();
  while (!p->stop_flag) p = p->parent;
  *p->stop_flag = true;
  std::coroutine_handle<promise>::from_promise(*p->parent).resume();
}

enum mode { complete, by_exception, by_stopped };

double run(mode m, int d, int n) {
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < n; ++i) {
    auto r = root(d);
    r.h.resume();  // runs down to the leaf, which suspends
    g_throw = m == by_exception;
    if (m == by_stopped) stop_chain(g_leaf);
    else g_leaf.resume();
  }
  return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / n;
}

int main() {
  const int n = 200000;
  std::printf("%5s %12s %14s %12s   (ns per chain: build + start + end)\n", "depth", "complete", "exception", "stopped");
  for (int d : {1, 2, 4, 8, 16}) {
    double c = run(complete, d, n), e = run(by_exception, d, n), s = run(by_stopped, d, n);
    std::printf("%5d %12.1f %14.1f %12.1f   exception +%.0f ns, stopped +%.0f ns\n", d, c, e, s, e - c, s - c);
  }
  return g_result == 2 ? 0 : 1;
}
