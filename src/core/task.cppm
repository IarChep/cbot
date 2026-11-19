export module cbot.core.task;
import std;

export namespace cbot {

template <class T = void>
class task;

// Live task frames when built with CBOT_COUNT_FRAMES (debug presets), else -1.
long live_frames() noexcept;

namespace detail {

// Frame allocation goes through these (core/task.cpp), so the live-frame counter is compiled into one
// implementation unit only (a -D on module interfaces breaks the std BMI CRC on GCC 16).
void* frame_alloc(std::size_t n);
void frame_free(void* p, std::size_t n) noexcept;

struct promise_base {
  static void* operator new(std::size_t n) { return frame_alloc(n); }
  static void operator delete(void* p, std::size_t n) noexcept { frame_free(p, n); }

  std::coroutine_handle<> continuation = std::noop_coroutine();
  std::exception_ptr exc;

  std::suspend_always initial_suspend() noexcept { return {}; }

  struct final_awaiter {
    bool await_ready() noexcept { return false; }
    // symmetric transfer: jump straight to whoever awaited us, stack stays flat
    template <class P>
    std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
      return h.promise().continuation;
    }
    void await_resume() noexcept {}
  };
  final_awaiter final_suspend() noexcept { return {}; }
  void unhandled_exception() noexcept { exc = std::current_exception(); }
};

template <class T>
struct promise : promise_base {
  std::optional<T> value;
  task<T> get_return_object() noexcept;
  template <class U = T>
  void return_value(U&& v) { value.emplace(std::forward<U>(v)); }
  T result() {
    if (exc) std::rethrow_exception(exc);
    return std::move(*value);
  }
};

template <>
struct promise<void> : promise_base {
  task<void> get_return_object() noexcept;
  void return_void() noexcept {}
  void result() {
    if (exc) std::rethrow_exception(exc);
  }
};

}  // namespace detail

// Lazy, move-only coroutine. Starts when awaited; exceptions propagate to the awaiter.
template <class T>
class [[nodiscard]] task {
 public:
  using promise_type = detail::promise<T>;
  using handle_type = std::coroutine_handle<promise_type>;

  task() = default;
  task(task&& o) noexcept : h_(std::exchange(o.h_, {})) {}
  task& operator=(task&& o) noexcept {
    if (this != &o) {
      if (h_) h_.destroy();
      h_ = std::exchange(o.h_, {});
    }
    return *this;
  }
  ~task() {
    if (h_) h_.destroy();
  }

  bool await_ready() const noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaiter) noexcept {
    h_.promise().continuation = awaiter;
    return h_;
  }
  T await_resume() { return h_.promise().result(); }

  handle_type handle() const noexcept { return h_; }

 private:
  explicit task(handle_type h) noexcept : h_(h) {}
  friend promise_type;
  handle_type h_;
};

namespace detail {
template <class T>
task<T> promise<T>::get_return_object() noexcept {
  return task<T>(std::coroutine_handle<promise<T>>::from_promise(*this));
}
inline task<void> promise<void>::get_return_object() noexcept {
  return task<void>(std::coroutine_handle<promise<void>>::from_promise(*this));
}
}  // namespace detail

}  // namespace cbot
