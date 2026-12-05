export module cbot.core.task;
import std;
import cbot.core.build_config;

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
  inline const char* what() const noexcept override { return "cancelled"; }
};

// Stop tokens of coroutines: like std::stop_source/stop_token/stop_callback, but for one loop
// thread only (every stop request in cbot is made there; shards::stop posts to each loop). No
// shared state, no reference count, no atomics: a token is a pointer to its source, a callback is
// a node in the source's intrusive list (stdexec's inplace_stop_token, without the thread safety;
// libstdc++ 16 has no inplace_stop_source). A token must not outlive its source: scopes and loops
// own the sources and outlive every coroutine that holds their tokens.
class stop_source;

namespace detail {
struct stop_callback_base {
  stop_callback_base* prev = nullptr;
  stop_callback_base* next = nullptr;
  stop_source* source = nullptr;  // null once fired or detached
  void (*fire)(stop_callback_base*) noexcept = nullptr;
};
}  // namespace detail

class stop_token {
 public:
  // `inline` on purpose: a member function defined in a class of a named module is not implicitly
  // inline (P1779), and these run on every await
  stop_token() noexcept = default;
  inline bool stop_requested() const noexcept;
  inline bool stop_possible() const noexcept { return s_ != nullptr; }
  friend bool operator==(stop_token, stop_token) noexcept = default;

 private:
  friend class stop_source;
  template <class F>
  friend class stop_callback;
  inline explicit stop_token(stop_source* s) noexcept : s_(s) {}
  stop_source* s_ = nullptr;
};

class stop_source {
 public:
  stop_source() noexcept = default;
  stop_source(const stop_source&) = delete;
  stop_source& operator=(const stop_source&) = delete;
  inline ~stop_source() {
    for (auto* c = head_; c; c = c->next) c->source = nullptr;  // their destructors then do nothing
  }
  inline stop_token get_token() noexcept { return stop_token(this); }
  inline bool stop_requested() const noexcept { return stopped_; }
  // Runs every callback once, in registration order reversed; a callback may register or remove
  // others. Loop thread only.
  inline bool request_stop() noexcept {
    if (stopped_) return false;
    stopped_ = true;
    while (auto* c = head_) {
      head_ = c->next;
      if (head_) head_->prev = nullptr;
      c->source = nullptr;
      c->fire(c);
    }
    return true;
  }

 private:
  template <class F>
  friend class stop_callback;
  bool stopped_ = false;
  detail::stop_callback_base* head_ = nullptr;
};

inline bool stop_token::stop_requested() const noexcept { return s_ && s_->stop_requested(); }

// Calls `f` once when the token's source is asked to stop; at once if it already was.
template <class F>
class stop_callback : detail::stop_callback_base {
 public:
  stop_callback(stop_token t, F f) noexcept(std::is_nothrow_move_constructible_v<F>) : f_(std::move(f)) {
    fire = [](detail::stop_callback_base* b) noexcept { static_cast<stop_callback*>(b)->f_(); };
    auto* s = t.s_;
    if (!s) return;
    if (s->stopped_) {
      f_();
      return;
    }
    source = s;
    next = s->head_;
    if (next) next->prev = this;
    s->head_ = this;
  }
  stop_callback(const stop_callback&) = delete;
  stop_callback& operator=(const stop_callback&) = delete;
  ~stop_callback() {
    if (!source) return;
    (prev ? prev->next : source->head_) = next;
    if (next) next->prev = prev;
  }

 private:
  F f_;
};

// Whether `e` holds cancelled (no rethrow: a cancellation passes many levels on shutdown).
inline bool is_cancelled(const std::exception_ptr& e) noexcept { return std::exception_ptr_cast<cancelled>(e) != nullptr; }

namespace detail {

// Every task frame is allocated here, inline: the live-frame counter exists only in CBOT_COUNT_FRAMES
// builds (a constant of the generated cbot.core.build_config, not a -D: that breaks the std BMI).
inline std::atomic<long> live_frame_count{0};
inline void* frame_alloc(std::size_t n) {
  void* p = ::operator new(n);
  if constexpr (build::count_frames) live_frame_count.fetch_add(1, std::memory_order_relaxed);
  return p;
}
inline void frame_free(void* p, std::size_t n) noexcept {
  if constexpr (build::count_frames) live_frame_count.fetch_sub(1, std::memory_order_relaxed);
  ::operator delete(p, n);
}

struct promise_base;
// From `p` up the awaiting chain to the nearest interception point: marks it stopped and returns
// the coroutine to resume there (null if it was already stopped). None at all: std::terminate.
std::coroutine_handle<> stopped_unwind(promise_base* p) noexcept;

struct promise_base {
  inline static void* operator new(std::size_t n) { return frame_alloc(n); }
  inline static void operator delete(void* p, std::size_t n) noexcept { frame_free(p, n); }

  std::coroutine_handle<> continuation = std::noop_coroutine();
  std::exception_ptr exc;
  stop_token stop;  // the scope's; inherited from the awaiting coroutine when not set
  promise_base* parent = nullptr;  // the awaiting coroutine (a cbot one), while awaited
  // An interception point awaits this coroutine: a stop of the chain below lands here, `stopped`
  // is set and `continuation` (the interception point) is resumed instead of this coroutine.
  bool intercept = false;
  bool stopped = false;
  bool shielded = false;     // starts even after a stop request (scope::join)
  bool unstoppable = false;  // ...and does not take the awaiting coroutine's stop token
  bool in_transaction = false;  // a database transaction runs in this frame (ask() refuses to wait below it)

  inline std::suspend_always initial_suspend() noexcept { return {}; }

  struct final_awaiter {
    inline bool await_ready() noexcept { return false; }
    // symmetric transfer: jump straight to whoever awaited us, stack stays flat
    template <class P>
    inline std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
      return h.promise().continuation;
    }
    inline void await_resume() noexcept {}
  };
  inline final_awaiter final_suspend() noexcept { return {}; }
  inline void unhandled_exception() noexcept { exc = std::current_exception(); }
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
  inline void return_void() noexcept {}
  inline void result() {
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
  void set_stop_token(stop_token t) noexcept { h_.promise().stop = t; }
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

// ---- awaitables that are not tasks --------------------------------------------------------

namespace detail {
template <class>
inline constexpr bool is_task_v = false;
template <class T>
inline constexpr bool is_task_v<task<T>> = true;
}  // namespace detail

// Something co_await accepts directly (an awaiter: sleep(), event::wait(), ...) that is not a
// task. APIs that take a task take these too, through detail::as_task.
template <class A>
concept awaitable = !detail::is_task_v<A> && std::move_constructible<A> && requires(A& a) {
  { a.await_ready() } -> std::convertible_to<bool>;
  a.await_resume();
};

template <awaitable A>
using await_result_t = decltype(std::declval<A&>().await_resume());

namespace detail {
// The awaiter as a task: one coroutine frame, only where a task is needed (spawn, run, combinators).
template <class A>
task<await_result_t<A>> as_task(A a) {
  if constexpr (std::is_void_v<await_result_t<A>>)
    co_await std::move(a);
  else
    co_return co_await std::move(a);
}

template <class A>
auto to_task(A a) {
  if constexpr (is_task_v<A>)
    return a;
  else
    return as_task(std::move(a));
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
  inline bool await_ready() const noexcept { return false; }
  template <class P>
  inline std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
    auto r = stopped_unwind(base_of(h));
    return r ? r : std::noop_coroutine();
  }
  inline void await_resume() noexcept {}  // never resumed
};

// The stop token of the coroutine behind `h` (empty for foreign coroutine types).
template <class P>
stop_token token_of(std::coroutine_handle<P> h) noexcept {
  if constexpr (requires { h.promise().stop; })
    return h.promise().stop;
  else
    return {};
}

// Whether the coroutine behind `h` was asked to stop (no token copy).
template <class P>
bool stop_requested(std::coroutine_handle<P> h) noexcept {
  if constexpr (requires { h.promise().stop; })
    return h.promise().stop.stop_requested();
  else
    return false;
}

// stop_callback target that calls self->on_stop(). Stop requests are made on the loop thread
// (scope::request_stop), so on_stop runs there too and may touch loop state.
template <class Self>
struct stop_hook {
  Self* self;
  void operator()() noexcept { self->on_stop(); }
};
template <class Self>
using stop_registration = std::optional<stop_callback<stop_hook<Self>>>;

// Whether the calling coroutine runs inside a frame marked in_transaction, up its awaiting chain
// (never suspends: the walk happens in await_suspend, which has the caller's handle).
struct in_transaction_awaiter {
  bool found = false;
  inline bool await_ready() const noexcept { return false; }
  template <class P>
  inline bool await_suspend(std::coroutine_handle<P> h) noexcept {
    for (auto* p = base_of(h); p && !found; p = p->parent) found = p->in_transaction;
    return false;
  }
  inline bool await_resume() const noexcept { return found; }
};

// Marks the calling coroutine's frame as running a transaction (never suspends).
struct mark_transaction_awaiter {
  inline bool await_ready() const noexcept { return false; }
  template <class P>
  inline bool await_suspend(std::coroutine_handle<P> h) noexcept {
    if (auto* p = base_of(h)) p->in_transaction = true;
    return false;
  }
  inline void await_resume() const noexcept {}
};

struct stop_token_awaiter {
  stop_token tok;
  inline bool await_ready() const noexcept { return false; }
  template <class P>
  inline bool await_suspend(std::coroutine_handle<P> h) noexcept {
    tok = token_of(h);
    return false;  // never actually suspends
  }
  inline stop_token await_resume() noexcept { return tok; }
};

}  // namespace detail

// co_await just_stopped(): the calling coroutine completes as stopped (it is never resumed).
inline detail::just_stopped_awaiter just_stopped() noexcept { return {}; }

// co_await detail::inside_transaction(): whether a caller up the awaiting chain runs a database
// transaction; co_await detail::mark_transaction(): the calling coroutine does (storage spec 7.2).
namespace detail {
inline in_transaction_awaiter inside_transaction() noexcept { return {}; }
inline mark_transaction_awaiter mark_transaction() noexcept { return {}; }
}  // namespace detail

// co_await this_stop_token(): the calling coroutine's stop token.
inline detail::stop_token_awaiter this_stop_token() noexcept { return {}; }

}  // namespace cbot
