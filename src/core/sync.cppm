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
