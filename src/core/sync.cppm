// Coroutine synchronisation on one loop: event, async_mutex.
export module cbot.core.sync;
import std;
export import cbot.core.loop;

export namespace cbot {

class event;

namespace detail {

struct event_waiter {
  std::coroutine_handle<> h;
  timer_id timer = 0;
  bool fired = false;
};

// co_await ev.wait(): an awaiter, no coroutine frame. The members are `inline` on purpose (a
// member defined in a non-template class of a named module is not implicitly inline, P1779).
struct [[nodiscard]] event_wait {
  event& ev;
  event_waiter w;
  std::chrono::milliseconds timeout{-1};
  promise_base* p = nullptr;
  bool timed_out = false;
  bool stopped = false;  // never resumed: the chain is destroyed by its interception point
  bool resumed = false;
  stop_registration<event_wait> stop;

  inline explicit event_wait(event& e, std::chrono::milliseconds t = std::chrono::milliseconds(-1)) noexcept
      : ev(e), timeout(t) {}
  inline event_wait(event_wait&& o) noexcept : ev(o.ev), timeout(o.timeout) {}  // before the await only
  event_wait& operator=(event_wait&&) = delete;
  // a frame destroyed while suspended here must not leave a waiter, a timer or a queued resume behind
  inline ~event_wait();
  inline bool await_ready() const noexcept { return false; }  // a set event still checks the stop token
  template <class P>
  bool await_suspend(std::coroutine_handle<P> h);
  inline void on_stop() noexcept;
  inline void await_resume() noexcept {
    resumed = true;
    stop.reset();
  }
};

// co_await ev.wait(timeout): false = timed out.
struct [[nodiscard]] timed_event_wait : event_wait {
  using event_wait::event_wait;
  inline bool await_resume() noexcept;
};

}  // namespace detail

// Manual-reset event: set() wakes every waiter and stays set until reset(). Loop thread only.
class event {
 public:
  event() = default;
  event(const event&) = delete;
  event& operator=(const event&) = delete;

  inline void set();
  inline void reset() noexcept { set_ = false; }
  inline bool is_set() const noexcept { return set_; }
  inline detail::event_wait wait() noexcept { return detail::event_wait(*this); }
  inline detail::timed_event_wait wait(std::chrono::milliseconds timeout) noexcept {  // false = timed out
    return detail::timed_event_wait(*this, timeout);
  }

 private:
  friend detail::event_wait;
  friend detail::timed_event_wait;
  bool set_ = false;
  std::vector<detail::event_waiter*> waiters_;
};

namespace detail {

inline event_wait::~event_wait() {
  if (!w.h || resumed || stopped) return;
  auto& loop = event_loop::current();
  if (w.fired) {
    loop.unschedule(w.h);  // set() already queued the resume
    return;
  }
  std::erase(ev.waiters_, &w);
  if (w.timer) loop.cancel_timer(w.timer);
}

template <class P>
bool event_wait::await_suspend(std::coroutine_handle<P> h) {
  if (stop_requested(h)) {
    w.h = h;
    stopped = true;
    schedule_stopped(base_of(h));
    return true;
  }
  if (ev.set_) return false;
  w.h = h;
  p = base_of(h);
  ev.waiters_.push_back(&w);
  if (timeout.count() >= 0) {
    auto& loop = event_loop::current();
    w.timer = loop.add_timer(loop.now() + timeout, [this] {
      std::erase(ev.waiters_, &w);
      timed_out = true;
      w.h.resume();
    });
  }
  if (auto tok = token_of(h); tok.stop_possible()) stop.emplace(tok, stop_hook<event_wait>{this});
  return true;
}

inline void event_wait::on_stop() noexcept {
  if (w.fired || timed_out || stopped) return;
  auto& loop = event_loop::current();
  std::erase(ev.waiters_, &w);
  if (w.timer) loop.cancel_timer(w.timer);
  stopped = true;
  schedule_stopped(p);
}

inline bool timed_event_wait::await_resume() noexcept {
  event_wait::await_resume();
  return ev.set_ || w.fired;
}

}  // namespace detail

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

  inline lock_awaiter lock() noexcept { return lock_awaiter{*this}; }
  // if (co_await m.lock_for(30s)) { ...; m.unlock(); }
  inline timed_awaiter lock_for(std::chrono::milliseconds timeout) noexcept { return timed_awaiter{*this, timeout}; }
  inline void unlock();

  // Unlocks in its destructor.
  class [[nodiscard]] guard {
   public:
    inline explicit guard(async_mutex& m) noexcept : m_(&m) {}
    inline guard(guard&& o) noexcept : m_(std::exchange(o.m_, nullptr)) {}
    guard& operator=(guard&&) = delete;
    inline ~guard() {
      if (m_) m_->unlock();
    }

   private:
    async_mutex* m_;
  };
  struct scoped_awaiter : lock_awaiter {
    using lock_awaiter::grant_awaiter;
    inline guard await_resume() {
      lock_awaiter::await_resume();
      return guard(owner);
    }
  };
  // auto g = co_await m.scoped();
  inline scoped_awaiter scoped() noexcept { return scoped_awaiter{*this}; }
  inline bool locked() const noexcept { return locked_; }

 private:
  friend lock_awaiter;
  inline bool try_take() noexcept {
    if (locked_) return false;
    locked_ = true;
    return true;
  }
  inline void give_back() { unlock(); }

  bool locked_ = false;
  std::deque<lock_awaiter*> waiters_;
};

// Counting semaphore for coroutines on one loop (one shard), FIFO: release() hands the unit
// straight to the first waiter. A waiting acquire() is cancellable (a stop stops the waiter).
class semaphore {
 public:
  using acquire_awaiter = detail::grant_awaiter<semaphore>;
  using timed_awaiter = detail::try_grant_awaiter<semaphore>;

  inline explicit semaphore(std::size_t n) noexcept : count_(n) {}
  semaphore(const semaphore&) = delete;
  semaphore& operator=(const semaphore&) = delete;

  inline acquire_awaiter acquire() noexcept { return acquire_awaiter{*this}; }
  // if (co_await s.acquire_for(30s)) { ...; s.release(); }
  inline timed_awaiter acquire_for(std::chrono::milliseconds timeout) noexcept { return timed_awaiter{*this, timeout}; }
  inline void release();
  inline std::size_t available() const noexcept { return count_; }
  // A unit now, without waiting (FIFO holds: a released unit goes straight to a waiter, so a unit is
  // left only when nobody waits).
  inline bool try_acquire() noexcept { return try_take(); }

 private:
  friend acquire_awaiter;
  inline bool try_take() noexcept {
    if (count_ == 0) return false;
    --count_;
    return true;
  }
  inline void give_back() { release(); }

  std::size_t count_;
  std::deque<acquire_awaiter*> waiters_;
};

// set() wakes every waiter. It walks the list in place and clears it, keeping its capacity: the
// next wait does not allocate (exchanging the vector away did, once per set/wait cycle). schedule()
// and cancel_timer() run no callbacks, so the list does not change meanwhile.
inline void event::set() {
  set_ = true;
  if (waiters_.empty()) return;
  auto& loop = event_loop::current();
  for (auto* w : waiters_) {
    w->fired = true;
    if (w->timer) loop.cancel_timer(w->timer);
    loop.schedule(w->h);
  }
  waiters_.clear();
}

inline void async_mutex::unlock() {
  if (waiters_.empty()) {
    locked_ = false;
    return;
  }
  auto* w = waiters_.front();  // ownership passes straight to the next waiter
  waiters_.pop_front();
  w->finish(lock_awaiter::outcome::granted, true);
}

inline void semaphore::release() {
  if (waiters_.empty()) {
    ++count_;
    return;
  }
  auto* w = waiters_.front();
  waiters_.pop_front();
  w->finish(acquire_awaiter::outcome::granted, true);
}

namespace detail {

// Intrusive FIFO of waiting awaiters (the links live in the awaiter): no allocation per wait.
template <class A>
struct wait_list {
  A* head = nullptr;
  A* tail = nullptr;
  bool empty() const noexcept { return head == nullptr; }
  void push_back(A* a) noexcept {
    a->prev = tail;
    a->next = nullptr;
    (tail ? tail->next : head) = a;
    tail = a;
  }
  A* pop_front() noexcept {
    A* a = head;
    erase(a);
    return a;
  }
  void erase(A* a) noexcept {
    (a->prev ? a->prev->next : head) = a->next;
    (a->next ? a->next->prev : tail) = a->prev;
    a->prev = a->next = nullptr;
  }
};

}  // namespace detail

// Bounded FIFO channel between coroutines of one loop (one shard), as Go's: send() waits while it
// is full, recv() while it is empty, and both are awaiters (no coroutine frame). A value sent to a
// waiting receiver goes straight to it; a receiver that takes from a full buffer moves the first
// waiting sender's value in behind. Both waits are cancellation points, also when ready. After
// close(), recv() drains what is left and then yields nullopt; send() throws std::logic_error.
// A receiver handed a value keeps it even if a stop comes before it runs (completion first); if
// its frame is destroyed before it runs, the value goes back to the front of the channel.
template <class T>
class channel {
 public:
  class send_awaiter;
  class recv_awaiter;

  explicit channel(std::size_t capacity) : cap_(capacity) {
    if (capacity == 0) throw std::invalid_argument("channel: capacity must be at least 1");
  }
  channel(const channel&) = delete;
  channel& operator=(const channel&) = delete;

  send_awaiter send(T v) { return send_awaiter(*this, std::move(v)); }
  recv_awaiter recv() noexcept { return recv_awaiter(*this); }
  void close();
  bool closed() const noexcept { return closed_; }
  std::size_t size() const noexcept { return buf_.size(); }

 private:
  enum class state : std::uint8_t { idle, waiting, done, closed, stopped };
  void hand_to(recv_awaiter* r, T v);
  void give_back(T v);  // a value whose receiver never ran: to the next receiver, else the front

  std::size_t cap_;
  std::deque<T> buf_;  // not a fixed ring: a value given back may go past the capacity
  detail::wait_list<send_awaiter> senders_;    // waiting only while buf_ is full
  detail::wait_list<recv_awaiter> receivers_;  // waiting only while buf_ is empty
  bool closed_ = false;
};

template <class T>
class [[nodiscard]] channel<T>::send_awaiter {
 public:
  send_awaiter(channel& c, T v) noexcept(std::is_nothrow_move_constructible_v<T>) : ch_(&c), value_(std::move(v)) {}
  send_awaiter(send_awaiter&& o) noexcept(std::is_nothrow_move_constructible_v<T>)  // before the await only
      : ch_(o.ch_), value_(std::move(o.value_)) {}
  send_awaiter& operator=(send_awaiter&&) = delete;
  ~send_awaiter() {
    if (!h_ || resumed_ || st_ == state::stopped) return;
    if (st_ == state::waiting)
      ch_->senders_.erase(this);
    else if (st_ == state::done || st_ == state::closed)
      event_loop::current().unschedule(h_);  // taken (or closed) while waiting: its resume was queued
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  bool await_suspend(std::coroutine_handle<P> hh) {
    if (detail::stop_requested(hh)) {
      h_ = hh;
      st_ = state::stopped;
      detail::schedule_stopped(detail::base_of(hh));
      return true;
    }
    auto& c = *ch_;
    if (c.closed_) {
      st_ = state::closed;
      return false;
    }
    if (!c.receivers_.empty()) {
      c.hand_to(c.receivers_.pop_front(), std::move(value_));
      return false;
    }
    if (c.buf_.size() < c.cap_) {
      c.buf_.push_back(std::move(value_));
      return false;
    }
    h_ = hh;
    p_ = detail::base_of(hh);
    st_ = state::waiting;
    c.senders_.push_back(this);
    if (auto tok = detail::token_of(hh); tok.stop_possible()) stop_.emplace(tok, detail::stop_hook<send_awaiter>{this});
    return true;
  }
  void on_stop() noexcept {
    if (st_ != state::waiting) return;
    ch_->senders_.erase(this);
    st_ = state::stopped;
    detail::schedule_stopped(p_);
  }
  void await_resume() {
    resumed_ = true;
    stop_.reset();
    if (st_ == state::closed) throw std::logic_error("channel: send after close");
  }

 private:
  friend class channel;
  friend struct detail::wait_list<send_awaiter>;
  channel* ch_;
  T value_;
  std::coroutine_handle<> h_;
  detail::promise_base* p_ = nullptr;
  send_awaiter* prev = nullptr;
  send_awaiter* next = nullptr;
  state st_ = state::idle;
  bool resumed_ = false;
  detail::stop_registration<send_awaiter> stop_;
};

template <class T>
class [[nodiscard]] channel<T>::recv_awaiter {
 public:
  explicit recv_awaiter(channel& c) noexcept : ch_(&c) {}
  recv_awaiter(recv_awaiter&& o) noexcept : ch_(o.ch_) {}  // before the await only
  recv_awaiter& operator=(recv_awaiter&&) = delete;
  ~recv_awaiter() {
    if (!h_ || resumed_ || st_ == state::stopped) return;
    if (st_ == state::waiting) {
      ch_->receivers_.erase(this);
      return;
    }
    event_loop::current().unschedule(h_);  // handed a value (or closed) while waiting
    if (value_) ch_->give_back(std::move(*value_));
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  bool await_suspend(std::coroutine_handle<P> hh) {
    if (detail::stop_requested(hh)) {
      h_ = hh;
      st_ = state::stopped;
      detail::schedule_stopped(detail::base_of(hh));
      return true;
    }
    auto& c = *ch_;
    if (!c.buf_.empty()) {
      value_.emplace(std::move(c.buf_.front()));
      c.buf_.pop_front();
      if (!c.senders_.empty()) {  // a place is free: the first waiting sender's value moves in
        auto* s = c.senders_.pop_front();
        c.buf_.push_back(std::move(s->value_));
        s->st_ = state::done;
        event_loop::current().schedule(s->h_);
      }
      return false;
    }
    if (c.closed_) return false;  // closed and drained: nullopt
    h_ = hh;
    p_ = detail::base_of(hh);
    st_ = state::waiting;
    c.receivers_.push_back(this);
    if (auto tok = detail::token_of(hh); tok.stop_possible()) stop_.emplace(tok, detail::stop_hook<recv_awaiter>{this});
    return true;
  }
  void on_stop() noexcept {
    if (st_ != state::waiting) return;  // handed a value already: it keeps it
    ch_->receivers_.erase(this);
    st_ = state::stopped;
    detail::schedule_stopped(p_);
  }
  std::optional<T> await_resume() noexcept(std::is_nothrow_move_constructible_v<T>) {
    resumed_ = true;
    stop_.reset();
    return std::move(value_);
  }

 private:
  friend class channel;
  friend struct detail::wait_list<recv_awaiter>;
  channel* ch_;
  std::optional<T> value_;
  std::coroutine_handle<> h_;
  detail::promise_base* p_ = nullptr;
  recv_awaiter* prev = nullptr;
  recv_awaiter* next = nullptr;
  state st_ = state::idle;
  bool resumed_ = false;
  detail::stop_registration<recv_awaiter> stop_;
};

template <class T>
void channel<T>::hand_to(recv_awaiter* r, T v) {
  r->value_.emplace(std::move(v));
  r->st_ = state::done;
  event_loop::current().schedule(r->h_);
}

template <class T>
void channel<T>::give_back(T v) {
  if (!receivers_.empty())
    hand_to(receivers_.pop_front(), std::move(v));
  else
    buf_.push_front(std::move(v));
}

template <class T>
void channel<T>::close() {
  closed_ = true;
  auto& loop = event_loop::current();
  while (!receivers_.empty()) {  // nothing is buffered while receivers wait: they get nullopt
    auto* r = receivers_.pop_front();
    r->st_ = state::closed;
    loop.schedule(r->h_);
  }
  while (!senders_.empty()) {  // their values are dropped; each send throws
    auto* s = senders_.pop_front();
    s->st_ = state::closed;
    loop.schedule(s->h_);
  }
}

}  // namespace cbot
