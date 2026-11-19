// Coroutine synchronisation on one loop: event, async_mutex, when_all.
export module cbot.core.sync;
import std;
export import cbot.core.loop;

export namespace cbot {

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

// FIFO async mutex for coroutines on one loop: unlock() hands the mutex to exactly one waiter.
// A waiting lock() is cancellable (throws cancelled); lock_for() also gives up after a timeout.
class async_mutex {
 public:
  struct lock_awaiter {
    async_mutex& m;
    std::coroutine_handle<> h;
    bool granted = false;    // unlock() handed us the mutex
    bool cancelled = false;  // a stop request took us out of the queue
    bool timed_out = false;  // the timeout took us out of the queue
    bool resumed = false;
    std::chrono::milliseconds timeout{-1};  // < 0: wait forever
    timer_id timer = 0;
    detail::stop_registration<lock_awaiter> stop;

    explicit lock_awaiter(async_mutex& mm, std::chrono::milliseconds t = std::chrono::milliseconds(-1)) noexcept
        : m(mm), timeout(t) {}
    lock_awaiter(const lock_awaiter&) = delete;
    ~lock_awaiter() {
      if (!h || resumed) return;  // frame destroyed while waiting here
      auto& loop = event_loop::current();
      if (granted) {
        loop.unschedule(h);
        m.unlock();  // the mutex was ours: pass it on
      } else if (cancelled || timed_out) {
        loop.unschedule(h);
      } else {
        std::erase(m.waiters_, this);
        if (timer) loop.cancel_timer(timer);
      }
    }
    bool await_ready() noexcept {
      if (m.locked_) return false;
      m.locked_ = true;
      return true;
    }
    template <class P>
    void await_suspend(std::coroutine_handle<P> hh) {
      h = hh;
      m.waiters_.push_back(this);
      if (timeout.count() >= 0) {
        auto& loop = event_loop::current();
        timer = loop.add_timer(loop.now() + timeout, [this] {
          std::erase(m.waiters_, this);
          timed_out = true;
          event_loop::current().schedule(h);
        });
      }
      if (auto tok = detail::token_of(hh); tok.stop_possible()) stop.emplace(tok, detail::stop_hook<lock_awaiter>{this});
    }
    void on_stop() noexcept {
      if (granted || cancelled || timed_out) return;
      std::erase(m.waiters_, this);
      cancelled = true;
      auto& loop = event_loop::current();
      if (timer) loop.cancel_timer(timer);
      loop.schedule(h);
    }
    void await_resume() {
      resumed = true;
      stop.reset();
      if (cancelled) throw cbot::cancelled{};
    }
  };
  lock_awaiter lock() noexcept { return lock_awaiter{*this}; }
  struct timed_awaiter : lock_awaiter {
    using lock_awaiter::lock_awaiter;
    bool await_resume() {  // false: timed out, the mutex is not ours
      lock_awaiter::await_resume();
      return !timed_out;
    }
  };
  // if (co_await m.lock_for(30s)) { ...; m.unlock(); }
  timed_awaiter lock_for(std::chrono::milliseconds timeout) noexcept { return timed_awaiter{*this, timeout}; }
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
    using lock_awaiter::lock_awaiter;
    guard await_resume() {
      lock_awaiter::await_resume();
      return guard(m);
    }
  };
  // auto g = co_await m.scoped();
  scoped_awaiter scoped() noexcept { return scoped_awaiter{*this}; }
  bool locked() const noexcept { return locked_; }

 private:
  bool locked_ = false;
  std::deque<lock_awaiter*> waiters_;
};

}  // namespace cbot

// ---------------------------------------------------------------------------------------------

namespace cbot::detail {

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

}  // namespace cbot::detail

export namespace cbot {

// Runs every task at once and waits for all; then rethrows the first failure in argument order.
// task<void> fills its slot with std::monostate.
template <class... T>
task<std::tuple<detail::all_slot<T>...>> when_all(task<T>... ts) {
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
task<std::vector<T>> when_all(std::vector<task<T>> ts) {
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

inline task<void> when_all(std::vector<task<void>> ts) {
  std::vector<std::optional<std::monostate>> slots(ts.size());
  std::vector<std::exception_ptr> errs(ts.size());
  detail::all_state st;
  st.left = ts.size();
  for (std::size_t i = 0; i < ts.size(); ++i) spawn(detail::all_one(std::move(ts[i]), slots[i], errs[i], st));
  if (st.left > 0) co_await st.done.wait();
  for (auto& e : errs)
    if (e) std::rethrow_exception(e);
}

// Phase-3 name of when_all, kept for the public API.
template <class... T>
auto all(task<T>... ts) {
  return when_all(std::move(ts)...);
}
template <class T>
auto all(std::vector<task<T>> ts) {
  return when_all(std::move(ts));
}

}  // namespace cbot
