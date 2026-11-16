export module cbot.net;
export import cbot.net.task;
import std;

export namespace cbot::net {

using clock = std::chrono::steady_clock;
using timer_id = std::uint64_t;

// Single-threaded event loop: IOCP on Windows (win/loop_iocp.cpp), epoll on Linux (linux/loop_epoll.cpp).
class event_loop {
 public:
  event_loop();
  ~event_loop();
  event_loop(const event_loop&) = delete;
  event_loop& operator=(const event_loop&) = delete;

  // Runs until `t` completes (returns its result / rethrows) or stop() is called.
  // Stopped early: void tasks just return, value tasks throw std::runtime_error.
  template <class T>
  T run(task<T> t);

  void stop() noexcept { stopped_ = true; }
  // Like stop(), but safe from a signal handler or another thread.
  void interrupt() noexcept {
    interrupted_.store(true);
    wake_platform();
  }
  // Ctrl+C / SIGINT / SIGTERM call interrupt() on this loop.
  void stop_on_interrupt();
  // Graceful mode: the first interrupt runs `fn` on the loop thread instead of stopping;
  // the next one stops at once.
  void on_interrupt(std::move_only_function<void()> fn) { interrupt_handler_ = std::move(fn); }
  // Thread-safe: queue `fn` to run on the loop thread.
  void post(std::move_only_function<void()> fn);
  // Loop thread only: resume `h` on the next iteration.
  void schedule(std::coroutine_handle<> h) { ready_.push_back(h); }

  timer_id add_timer(clock::time_point when, std::move_only_function<void()> fn);
  void cancel_timer(timer_id id) { cancelled_.insert(id); }

  // Platform handle (IOCP HANDLE / epoll fd) for the socket layer.
  void* native_handle() const noexcept { return native_; }

  static event_loop& current();

  // Thread pool for blocking work (DNS, DB drivers, file IO).
  void submit_blocking(std::move_only_function<void()> job);

 private:
  struct timer {
    clock::time_point when;
    timer_id id;
    mutable std::move_only_function<void()> fn;
    bool operator>(const timer& o) const { return when > o.when; }
  };

  void run_once();
  void wait_platform(std::chrono::milliseconds timeout);  // platform specific
  void wake_platform();                                   // platform specific
  void open_platform();                                   // platform specific
  void close_platform();                                  // platform specific
  void drain_posted();
  std::chrono::milliseconds next_timeout() const;
  void fire_timers();
  void start_pool();

  void* native_ = nullptr;
  std::intptr_t wake_fd_ = -1;  // Linux eventfd for post(); unused on Windows
  bool stopped_ = false;
  std::atomic<bool> interrupted_{false};
  std::move_only_function<void()> interrupt_handler_;
  std::deque<std::coroutine_handle<>> ready_;
  std::priority_queue<timer, std::vector<timer>, std::greater<>> timers_;
  std::unordered_set<timer_id> cancelled_;
  timer_id next_timer_ = 1;

  std::mutex posted_mtx_;
  std::vector<std::move_only_function<void()>> posted_;

  std::mutex pool_mtx_;
  std::condition_variable_any pool_cv_;
  std::deque<std::move_only_function<void()>> pool_jobs_;
  std::vector<std::jthread> pool_;  // last member: joined first on destruction
};

// Fire-and-forget: starts on the next loop turn; exceptions are logged, the loop keeps running.
void spawn(task<void> t);

namespace detail {
template <class F>
task<void> call_owned(F f) {  // `f` lives in this frame, so its captures outlive every suspension
  co_await f();
}
}  // namespace detail

// spawn([captures]() -> task<> { ... }): the callable is kept alive until its coroutine finishes.
template <class F>
  requires std::invocable<F&> && std::same_as<std::invoke_result_t<F&>, task<void>>
void spawn(F f) {
  spawn(detail::call_owned(std::move(f)));
}

// Manual-reset event: set() wakes every waiter and stays set until reset(). Loop thread only.
class event {
 public:
  event() = default;
  event(const event&) = delete;
  event& operator=(const event&) = delete;

  void set();
  void reset() noexcept { set_ = false; }
  bool is_set() const noexcept { return set_; }
  task<void> wait();
  task<bool> wait(std::chrono::milliseconds timeout);  // false = timed out

 private:
  struct waiter {
    std::coroutine_handle<> h;
    timer_id timer = 0;
    bool fired = false;
  };
  struct awaiter;
  bool set_ = false;
  std::vector<waiter*> waiters_;
};

// Awaitable sleep.
task<void> sleep(std::chrono::milliseconds d);

// Runs `f` on the thread pool and resumes on the loop thread with its result (or exception).
template <class F>
task<std::invoke_result_t<F>> run_blocking(F f);

// FIFO async mutex for coroutines on one loop.
class async_mutex {
 public:
  struct lock_awaiter {
    async_mutex& m;
    bool await_ready() noexcept {
      if (m.locked_) return false;
      m.locked_ = true;
      return true;
    }
    void await_suspend(std::coroutine_handle<> h) { m.waiters_.push_back(h); }
    void await_resume() noexcept {}
  };
  lock_awaiter lock() noexcept { return {*this}; }
  void unlock();

  // Unlocks in its destructor.
  class [[nodiscard]] guard {
   public:
    explicit guard(async_mutex& m) noexcept : m_(&m) {}
    guard(guard&& o) noexcept : m_(std::exchange(o.m_, nullptr)) {}
    guard& operator=(guard&&) = delete;
    ~guard() {
      if (m_) m_->unlock();
    }

   private:
    async_mutex* m_;
  };
  struct scoped_awaiter : lock_awaiter {
    guard await_resume() noexcept { return guard(m); }
  };
  // auto g = co_await m.scoped();
  scoped_awaiter scoped() noexcept { return {{*this}}; }
  bool locked() const noexcept { return locked_; }

 private:
  bool locked_ = false;
  std::deque<std::coroutine_handle<>> waiters_;
};

}  // namespace cbot::net

// ---------------------------------------------------------------------------------------------

namespace cbot::net::detail {

template <class T>
struct run_state {
  std::optional<std::conditional_t<std::is_void_v<T>, std::monostate, T>> value;
  std::exception_ptr exc;
  bool done = false;
};

template <class T>
struct run_driver {
  struct promise_type {
    run_driver get_return_object() noexcept { return {}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
  };
};

// Shared state: if run() returns early (stop), a task finishing later still writes valid memory.
template <class T>
run_driver<T> drive(task<T> t, std::shared_ptr<run_state<T>> st) {
  try {
    if constexpr (std::is_void_v<T>) {
      co_await std::move(t);
      st->value.emplace();
    } else {
      st->value.emplace(co_await std::move(t));
    }
  } catch (...) {
    st->exc = std::current_exception();
  }
  st->done = true;
}

}  // namespace cbot::net::detail

namespace cbot::net {

template <class T>
T event_loop::run(task<T> t) {
  stopped_ = false;
  auto st = std::make_shared<detail::run_state<T>>();
  detail::drive(std::move(t), st);  // runs inline until the first suspension
  while (!st->done && !stopped_) run_once();
  stopped_ = false;
  if (st->exc) std::rethrow_exception(st->exc);
  if constexpr (!std::is_void_v<T>) {
    if (!st->value) throw std::runtime_error("event loop stopped before task completed");
    return std::move(*st->value);
  }
}

template <class F>
task<std::invoke_result_t<F>> run_blocking(F f) {
  using R = std::invoke_result_t<F>;
  struct awaiter {
    F& f;
    std::conditional_t<std::is_void_v<R>, bool, std::optional<R>> result{};
    std::exception_ptr exc;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) {
      auto* loop = &event_loop::current();
      loop->submit_blocking([this, h, loop] {
        try {
          if constexpr (std::is_void_v<R>)
            f();
          else
            result.emplace(f());
        } catch (...) {
          exc = std::current_exception();
        }
        loop->post([h] { h.resume(); });
      });
    }
    R await_resume() {
      if (exc) std::rethrow_exception(exc);
      if constexpr (!std::is_void_v<R>) return std::move(*result);
    }
  };
  co_return co_await awaiter{f};
}

}  // namespace cbot::net

// ---------------------------------------------------------------------------------------------

namespace cbot::net::detail {

template <class T>
using all_slot = std::conditional_t<std::is_void_v<T>, std::monostate, T>;

struct all_state {
  std::size_t left = 0;
  event done;
};

template <class T>
task<void> all_one(task<T> t, std::optional<all_slot<T>>& slot, std::exception_ptr& err, all_state& st) {
  try {
    if constexpr (std::is_void_v<T>) {
      co_await std::move(t);
      slot.emplace();
    } else {
      slot.emplace(co_await std::move(t));
    }
  } catch (...) {
    err = std::current_exception();
  }
  if (--st.left == 0) st.done.set();
}

}  // namespace cbot::net::detail

export namespace cbot::net {

// Runs every task at once and waits for all; then rethrows the first failure in argument order.
// task<void> fills its slot with std::monostate.
template <class... T>
task<std::tuple<detail::all_slot<T>...>> all(task<T>... ts) {
  std::tuple<std::optional<detail::all_slot<T>>...> slots;
  std::array<std::exception_ptr, sizeof...(T)> errs;
  detail::all_state st;
  st.left = sizeof...(T);
  std::tuple<task<T>...> tasks(std::move(ts)...);
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (spawn(detail::all_one(std::move(std::get<I>(tasks)), std::get<I>(slots), errs[I], st)), ...);
  }(std::index_sequence_for<T...>{});
  if (st.left > 0) co_await st.done.wait();
  for (auto& e : errs)
    if (e) std::rethrow_exception(e);
  co_return [&]<std::size_t... I>(std::index_sequence<I...>) {
    return std::tuple<detail::all_slot<T>...>(std::move(*std::get<I>(slots))...);
  }(std::index_sequence_for<T...>{});
}

template <class T>
task<std::vector<T>> all(std::vector<task<T>> ts) {
  std::vector<std::optional<T>> slots(ts.size());
  std::vector<std::exception_ptr> errs(ts.size());
  detail::all_state st;
  st.left = ts.size();
  for (std::size_t i = 0; i < ts.size(); ++i) spawn(detail::all_one(std::move(ts[i]), slots[i], errs[i], st));
  if (st.left > 0) co_await st.done.wait();
  for (auto& e : errs)
    if (e) std::rethrow_exception(e);
  std::vector<T> out;
  out.reserve(slots.size());
  for (auto& v : slots) out.push_back(std::move(*v));
  co_return out;
}

inline task<void> all(std::vector<task<void>> ts) {
  std::vector<std::optional<std::monostate>> slots(ts.size());
  std::vector<std::exception_ptr> errs(ts.size());
  detail::all_state st;
  st.left = ts.size();
  for (std::size_t i = 0; i < ts.size(); ++i) spawn(detail::all_one(std::move(ts[i]), slots[i], errs[i], st));
  if (st.left > 0) co_await st.done.wait();
  for (auto& e : errs)
    if (e) std::rethrow_exception(e);
}

}  // namespace cbot::net
