export module cbot.core.task;
import std;

export namespace cbot {

template <class T = void>
class task;

// Live task frames when built with CBOT_COUNT_FRAMES (debug presets), else -1.
long live_frames() noexcept;

// Cancellation is not an exception inside coroutines: a stopped coroutine is never resumed, the
// stop goes up to the nearest interception point (stopped_as_optional, a scope's child, loop.run,
// shards::run) and the frames in between are destroyed (P2300 set_stopped, P3552). Only the
// synchronous boundaries, event_loop::run and shards::run, report a stopped task by throwing this.
struct cancelled : std::exception {
  const char* what() const noexcept override { return "cancelled"; }
};

// Whether `e` holds cancelled (no rethrow: a cancellation passes many levels on shutdown).
inline bool is_cancelled(const std::exception_ptr& e) noexcept { return std::exception_ptr_cast<cancelled>(e) != nullptr; }

namespace detail {

// Frame allocation goes through these (core/task.cpp), so the live-frame counter is compiled into one
// implementation unit only (a -D on module interfaces breaks the std BMI CRC on GCC 16).
void* frame_alloc(std::size_t n);
void frame_free(void* p, std::size_t n) noexcept;

struct promise_base;
// From `p` up the awaiting chain to the nearest interception point: marks it stopped and returns
// the coroutine to resume there (null if it was already stopped). None at all: std::terminate.
std::coroutine_handle<> stopped_unwind(promise_base* p) noexcept;

struct promise_base {
  static void* operator new(std::size_t n) { return frame_alloc(n); }
  static void operator delete(void* p, std::size_t n) noexcept { frame_free(p, n); }

  std::coroutine_handle<> continuation = std::noop_coroutine();
  std::exception_ptr exc;
  std::stop_token stop;  // the scope's; inherited from the awaiting coroutine when not set
  promise_base* parent = nullptr;  // the awaiting coroutine (a cbot one), while awaited
  // An interception point awaits this coroutine: a stop of the chain below lands here, `stopped`
  // is set and `continuation` (the interception point) is resumed instead of this coroutine.
  bool intercept = false;
  bool stopped = false;
  bool shielded = false;     // starts even after a stop request (scope::join)
  bool unstoppable = false;  // ...and does not take the awaiting coroutine's stop token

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
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> awaiter) noexcept {
    auto& p = h_.promise();
    p.continuation = awaiter;
    if constexpr (requires { awaiter.promise().stop; })
      if (!p.unstoppable && !p.stop.stop_possible()) p.stop = awaiter.promise().stop;  // flows down the chain
    if constexpr (std::derived_from<P, detail::promise_base>) {
      p.parent = &awaiter.promise();
      // a stopped coroutine does not start new work (as exec::task in stdexec): it stops right here
      if (!p.shielded && awaiter.promise().stop.stop_requested()) {
        auto r = detail::stopped_unwind(&awaiter.promise());
        return r ? r : std::noop_coroutine();
      }
    }
    return h_;
  }
  // Scopes give their children the scope's token before starting them.
  void set_stop_token(std::stop_token t) noexcept { h_.promise().stop = std::move(t); }
  T await_resume() { return h_.promise().result(); }

  handle_type handle() const noexcept { return h_; }

 private:
  explicit task(handle_type h) noexcept : h_(h) {}
  friend promise_type;
  handle_type h_;
};

namespace detail {
// Starts even after a stop request, for an await that must run while stopping (joining children).
// Its own waits still see the stop.
template <class T>
task<T> shield(task<T> t) noexcept {
  t.handle().promise().shielded = true;
  return t;
}

// Starts even after a stop request and never sees one (Trio's shielded scope, Kotlin's
// NonCancellable): for cleanup that must finish, such as a ROLLBACK or closing a dispatcher.
template <class T>
task<T> unstoppable(task<T> t) noexcept {
  t.handle().promise().shielded = true;
  t.handle().promise().unstoppable = true;
  return t;
}

template <class T>
task<T> promise<T>::get_return_object() noexcept {
  return task<T>(std::coroutine_handle<promise<T>>::from_promise(*this));
}
inline task<void> promise<void>::get_return_object() noexcept {
  return task<void>(std::coroutine_handle<promise<void>>::from_promise(*this));
}
}  // namespace detail

// ---- cancellation helpers for awaiters ------------------------------------------------------

namespace detail {

// The cbot promise behind `h`, or nullptr for other coroutine types.
template <class P>
promise_base* base_of(std::coroutine_handle<P> h) noexcept {
  if constexpr (std::derived_from<P, promise_base>)
    return &h.promise();
  else
    return nullptr;
}

// co_await just_stopped(): ends the calling coroutine as stopped.
struct just_stopped_awaiter {
  bool await_ready() const noexcept { return false; }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    auto r = stopped_unwind(base_of(h));
    return r ? r : std::noop_coroutine();
  }
  void await_resume() noexcept {}  // never resumed
};

// The stop token of the coroutine behind `h` (empty for foreign coroutine types).
template <class P>
std::stop_token token_of(std::coroutine_handle<P> h) noexcept {
  if constexpr (requires { h.promise().stop; })
    return h.promise().stop;
  else
    return {};
}

// Whether the coroutine behind `h` was asked to stop (no token copy: one atomic load).
template <class P>
bool stop_requested(std::coroutine_handle<P> h) noexcept {
  if constexpr (requires { h.promise().stop; })
    return h.promise().stop.stop_requested();
  else
    return false;
}

// std::stop_callback target that calls self->on_stop(). Stop requests are made on the loop thread
// (scope::request_stop), so on_stop runs there too and may touch loop state.
template <class Self>
struct stop_hook {
  Self* self;
  void operator()() noexcept { self->on_stop(); }
};
template <class Self>
using stop_registration = std::optional<std::stop_callback<stop_hook<Self>>>;

struct stop_token_awaiter {
  std::stop_token tok;
  bool await_ready() const noexcept { return false; }
  template <class P>
  bool await_suspend(std::coroutine_handle<P> h) noexcept {
    tok = token_of(h);
    return false;  // never actually suspends
  }
  std::stop_token await_resume() noexcept { return std::move(tok); }
};

}  // namespace detail

// co_await just_stopped(): the calling coroutine completes as stopped (it is never resumed).
inline detail::just_stopped_awaiter just_stopped() noexcept { return {}; }

// co_await this_stop_token(): the calling coroutine's stop token.
inline detail::stop_token_awaiter this_stop_token() noexcept { return {}; }

}  // namespace cbot
