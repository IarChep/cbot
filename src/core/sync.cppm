// Coroutine synchronisation on one loop: event, async_mutex.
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

namespace detail {

// One waiter of a FIFO hand-off primitive (async_mutex, semaphore): the releasing side gives the
// resource straight to the first waiter, so a release wakes exactly one coroutine. The wait is
// cancellable (a stop request stops the coroutine), may time out, and ends early when the owner is
// closed. It is a cancellation point even when the resource is free: a stop request stops the
// coroutine before it takes the resource.
// Owner: bool try_take() noexcept; void give_back(); std::deque<grant_awaiter*> waiters_;
// optionally bool closed_.
template <class Owner>
struct grant_awaiter {
  enum class outcome : std::uint8_t { waiting, granted, cancelled, timed_out, closed };

  Owner& owner;
  std::chrono::milliseconds timeout{-1};  // < 0: wait forever
  std::coroutine_handle<> h;
  promise_base* p = nullptr;
  timer_id timer = 0;
  outcome out = outcome::waiting;  // stays `waiting` when await_suspend took the resource at once
  bool resumed = false;
  stop_registration<grant_awaiter> stop;

  explicit grant_awaiter(Owner& o, std::chrono::milliseconds t = std::chrono::milliseconds(-1)) noexcept
      : owner(o), timeout(t) {}
  grant_awaiter(const grant_awaiter&) = delete;
  grant_awaiter& operator=(const grant_awaiter&) = delete;
  ~grant_awaiter() {
    if (!h || resumed || out == outcome::cancelled) return;  // a frame destroyed while waiting here
    auto& loop = event_loop::current();
    if (out == outcome::waiting) {
      std::erase(owner.waiters_, this);
      if (timer) loop.cancel_timer(timer);
      return;
    }
    loop.unschedule(h);
    if (out == outcome::granted) owner.give_back();  // it was ours: pass it on
  }

  bool await_ready() const noexcept { return false; }  // the fast path is in await_suspend: it sees the token
  template <class P>
  bool await_suspend(std::coroutine_handle<P> hh) {
    if (stop_requested(hh)) {
      h = hh;
      out = outcome::cancelled;
      schedule_stopped(base_of(hh));
      return true;
    }
    if (owner.try_take()) return false;  // `out` stays `waiting`: acquired
    if constexpr (requires { owner.closed_; })
      if (owner.closed_) {
        out = outcome::closed;
        return false;
      }
    h = hh;
    p = base_of(hh);
    owner.waiters_.push_back(this);
    if (timeout.count() >= 0) {
      auto& loop = event_loop::current();
      timer = loop.add_timer(loop.now() + timeout, [this] { finish(outcome::timed_out, false); });
    }
    if (auto tok = token_of(hh); tok.stop_possible()) stop.emplace(tok, stop_hook<grant_awaiter>{this});
    return true;
  }
  // The owner calls this with the waiter already popped (granted, closed); a timeout or a stop
  // request calls it while the waiter is still queued.
  void finish(outcome o, bool popped) noexcept {
    if (out != outcome::waiting) return;
    out = o;
    if (!popped) std::erase(owner.waiters_, this);
    auto& loop = event_loop::current();
    if (timer && o != outcome::timed_out) loop.cancel_timer(timer);
    if (o == outcome::cancelled)
      schedule_stopped(p);  // never resumed: the chain is destroyed by its interception point
    else
      loop.schedule(h);
  }
  void on_stop() noexcept { finish(outcome::cancelled, false); }
  void await_resume() noexcept {
    resumed = true;
    stop.reset();
  }
  // After the await: the resource is ours (not timed out, not closed).
  bool acquired() const noexcept { return out == outcome::waiting || out == outcome::granted; }
};

// grant_awaiter whose co_await yields acquired().
template <class Owner>
struct try_grant_awaiter : grant_awaiter<Owner> {
  using grant_awaiter<Owner>::grant_awaiter;
  bool await_resume() {
    grant_awaiter<Owner>::await_resume();
    return this->acquired();
  }
};

}  // namespace detail

// FIFO async mutex for coroutines on one loop: unlock() hands the mutex to exactly one waiter.
// A waiting lock() is cancellable (a stop stops the waiter); lock_for() also gives up after a timeout.
class async_mutex {
 public:
  using lock_awaiter = detail::grant_awaiter<async_mutex>;
  using timed_awaiter = detail::try_grant_awaiter<async_mutex>;

  lock_awaiter lock() noexcept { return lock_awaiter{*this}; }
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
    using lock_awaiter::grant_awaiter;
    guard await_resume() {
      lock_awaiter::await_resume();
      return guard(owner);
    }
  };
  // auto g = co_await m.scoped();
  scoped_awaiter scoped() noexcept { return scoped_awaiter{*this}; }
  bool locked() const noexcept { return locked_; }

 private:
  friend lock_awaiter;
  bool try_take() noexcept {
    if (locked_) return false;
    locked_ = true;
    return true;
  }
  void give_back() { unlock(); }

  bool locked_ = false;
  std::deque<lock_awaiter*> waiters_;
};

// Counting semaphore for coroutines on one loop (one shard), FIFO: release() hands the unit
// straight to the first waiter. A waiting acquire() is cancellable (a stop stops the waiter).
class semaphore {
 public:
  using acquire_awaiter = detail::grant_awaiter<semaphore>;

  explicit semaphore(std::size_t n) noexcept : count_(n) {}
  semaphore(const semaphore&) = delete;
  semaphore& operator=(const semaphore&) = delete;

  acquire_awaiter acquire() noexcept { return acquire_awaiter{*this}; }
  void release();
  std::size_t available() const noexcept { return count_; }

 private:
  friend acquire_awaiter;
  template <class>
  friend class channel;
  bool try_take() noexcept {
    if (count_ == 0) return false;
    --count_;
    return true;
  }
  void give_back() { release(); }
  // channel: co_await yields false once closed and empty
  detail::try_grant_awaiter<semaphore> take() noexcept { return detail::try_grant_awaiter<semaphore>{*this}; }
  void close();  // waiters wake with nothing; later waits return at once with nothing

  std::size_t count_;
  bool closed_ = false;
  std::deque<acquire_awaiter*> waiters_;
};

// Bounded FIFO channel between coroutines of one loop (one shard). send() waits while it is full,
// recv() while it is empty; both waits are cancellable. After close(), recv() drains what is left
// and then yields nullopt; send() throws std::logic_error.
template <class T>
class channel {
 public:
  explicit channel(std::size_t capacity) : slots_(capacity), items_(0) {
    if (capacity == 0) throw std::invalid_argument("channel: capacity must be at least 1");
  }
  channel(const channel&) = delete;
  channel& operator=(const channel&) = delete;

  task<void> send(T v);
  task<std::optional<T>> recv();
  void close() {
    closed_ = true;
    slots_.close();
    items_.close();
  }
  bool closed() const noexcept { return closed_; }
  std::size_t size() const noexcept { return buf_.size(); }

 private:
  semaphore slots_;  // free places in buf_
  semaphore items_;  // values in buf_
  std::deque<T> buf_;
  bool closed_ = false;
};

template <class T>
task<void> channel<T>::send(T v) {
  if (closed_ || !co_await slots_.take()) throw std::logic_error("channel: send after close");
  buf_.push_back(std::move(v));
  items_.release();
}

template <class T>
task<std::optional<T>> channel<T>::recv() {
  if (!co_await items_.take()) co_return std::nullopt;  // closed and drained
  std::optional<T> v(std::move(buf_.front()));
  buf_.pop_front();
  slots_.release();
  co_return v;
}

}  // namespace cbot
