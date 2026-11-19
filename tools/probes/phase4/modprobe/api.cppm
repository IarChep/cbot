module;
#include <coroutine>
#include <exception>
#include <utility>
#include <string_view>
#include <algorithm>
#include <cstddef>
export module api;
export namespace on {
template <std::size_t N> struct command { char s[N]{}; consteval command(const char (&a)[N]) { std::copy_n(a, N, s); } constexpr std::string_view view() const { return {s, N - 1}; } };
struct button {};
}
export struct context { std::string_view text; int out = 0; };
export template <class T = void> struct task {
  struct promise_type {
    std::coroutine_handle<> cont = std::noop_coroutine();
    task get_return_object() { return task{std::coroutine_handle<promise_type>::from_promise(*this)}; }
    std::suspend_always initial_suspend() noexcept { return {}; }
    struct fin { bool await_ready() noexcept { return false; } std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept { return h.promise().cont; } void await_resume() noexcept {} };
    fin final_suspend() noexcept { return {}; }
    void return_void() {} void unhandled_exception() { std::terminate(); }
  };
  std::coroutine_handle<promise_type> h;
  task(task&& o) noexcept : h(std::exchange(o.h, {})) {}
  explicit task(std::coroutine_handle<promise_type> h) : h(h) {}
  ~task() { if (h) h.destroy(); }
  void run() { h.resume(); }
};
