export module cbot.core.loop;
export import cbot.core.task;
import std;

export namespace cbot {

using clock = std::chrono::steady_clock;
using timer_id = std::uint64_t;

class event_loop;

namespace detail {

// A task_set child's links; the node lives in the child's promise, so a spawn allocates nothing
// beyond the child's frame.
struct task_node {
  task_node* prev = nullptr;
  task_node* next = nullptr;
  void* frame = nullptr;
};

// Detached child coroutines owned by a set: each child gets the set's stop token, failures go to
// on_error, on_empty fires when the last one finishes, and destroy_all() destroys whatever is still
// suspended (their awaiters unregister themselves). Loop thread only. Used by event_loop (spawn)
// and by cbot::scope. A set registers with the loop of its first spawn: stopping that loop
// (event_loop::cancel_all, shards::stop, ~event_loop) cancels the set too, and a loop never goes
// away while one of its sets still has children.
class task_set {
 public:
  task_set() = default;
  task_set(const task_set&) = delete;
  task_set& operator=(const task_set&) = delete;
  ~task_set();

  void spawn(task<void> t);  // starts on the next loop turn
  inline std::size_t active() const noexcept { return count_; }
  inline void request_stop() noexcept { src_.request_stop(); }
  inline stop_token token() noexcept { return src_.get_token(); }
  inline bool stop_requested() const noexcept { return src_.stop_requested(); }
  void destroy_all() noexcept;

  std::move_only_function<void(std::exception_ptr)> on_error;  // a child threw (a stopped child did not)
  std::move_only_function<void()> on_empty;                    // the last child finished

  void finished(task_node* n, std::exception_ptr e) noexcept;  // called by a child's final suspend

 private:
  friend class cbot::event_loop;
  stop_source src_;
  inline void link(task_node* n) noexcept {
    n->prev = nullptr;
    n->next = first_;
    if (first_) first_->prev = n;
    first_ = n;
    ++count_;
  }
  inline void unlink(task_node* n) noexcept {
    (n->prev ? n->prev->next : first_) = n->next;
    if (n->next) n->next->prev = n->prev;
    --count_;
  }
  task_node* first_ = nullptr;  // the children (intrusive list)
  std::size_t count_ = 0;
  event_loop* loop_ = nullptr;      // the loop this set is registered with (its own, for a root)
};

// Unbounded single-producer single-consumer job queue between two shard threads. Blocks of 256
// slots: a push allocates once per block, never blocks and never reorders.
class spsc_queue {
 public:
  using job = std::move_only_function<void()>;
  spsc_queue();
  ~spsc_queue();
  spsc_queue(const spsc_queue&) = delete;
  spsc_queue& operator=(const spsc_queue&) = delete;

  void push(job j);            // producer thread only
  bool has_jobs() const noexcept;  // consumer thread only (seq_cst: the sleep check in turn())
  std::size_t drain();         // consumer thread only: runs every job published so far

 private:
  struct block;
  alignas(64) std::unique_ptr<block> head_;  // consumer side; owns the chain
  alignas(64) block* tail_;                  // producer side; borrowed from the chain
  std::size_t tail_pos_ = 0;
};

// Pins the calling thread to one CPU (sched_setaffinity / SetThreadAffinityMask). Best effort.
void pin_current_thread(std::size_t cpu) noexcept;

}  // namespace detail

// Threads for blocking work (DNS, DB drivers, file IO). Threads start on the first submit. The
// destructor joins them; jobs already queued still run.
class blocking_pool {
 public:
  explicit blocking_pool(std::size_t threads = 0);  // 0: max(2, hardware_concurrency)
  ~blocking_pool();
  blocking_pool(const blocking_pool&) = delete;
  blocking_pool& operator=(const blocking_pool&) = delete;

  void submit(std::move_only_function<void()> job);  // any thread
  inline std::size_t size() const noexcept { return size_; }

 private:
  std::size_t size_;
  std::mutex m_;
  std::condition_variable_any cv_;
  std::deque<std::move_only_function<void()>> jobs_;
  std::vector<std::jthread> threads_;
};

class event_loop;

namespace detail {
// What loop_handles share: the loop, until ~event_loop clears it under the mutex.
struct loop_anchor {
  std::mutex m;
  event_loop* loop = nullptr;
};
}  // namespace detail

// A loop's address that may outlive the loop (event_loop::handle()): post() from any thread queues
// `fn` on the loop's thread, or returns false (and drops `fn`) once the loop is gone or going.
class loop_handle {
 public:
  loop_handle() = default;
  bool post(std::move_only_function<void()> fn) const;

 private:
  friend class event_loop;
  inline explicit loop_handle(std::shared_ptr<detail::loop_anchor> a) noexcept : a_(std::move(a)) {}
  std::shared_ptr<detail::loop_anchor> a_;
};

// Single-threaded event loop: IOCP on Windows (win/loop_iocp.cpp), epoll on Linux (linux/loop_epoll.cpp).
class event_loop {
 public:
  event_loop();
  ~event_loop();
  event_loop(const event_loop&) = delete;
  event_loop& operator=(const event_loop&) = delete;

  // Loop thread: a handle other threads may post through, safe after this loop is gone.
  loop_handle handle();

  // run(sleep(1ms)), run(ev.wait()): an awaiter, run as a task.
  template <awaitable A>
  inline await_result_t<A> run(A a) {
    return run(detail::as_task(std::move(a)));
  }
  // Runs until `t` completes (returns its result / rethrows) or stop() is called.
  // Stopped early: void tasks just return, value tasks throw std::runtime_error. A stopped `t`
  // (cancelled, see cbot::cancelled) throws cancelled.
  template <class T>
  T run(task<T> t);

  inline void stop() noexcept { stopped_ = true; }
  // Like stop(), but safe from a signal handler or another thread.
  inline void interrupt() noexcept {
    interrupted_.store(true);
    wake_platform();
  }
  // Ctrl+C / SIGINT / SIGTERM call interrupt() on this loop.
  void stop_on_interrupt();
  // Graceful mode: the first interrupt runs `fn` on the loop thread instead of stopping;
  // the next one stops at once.
  inline void on_interrupt(std::move_only_function<void()> fn) { interrupt_handler_ = std::move(fn); }
  // Thread-safe: queue `fn` to run on the loop thread.
  void post(std::move_only_function<void()> fn);
  // Loop thread only: resume `h` on the next iteration.
  inline void schedule(std::coroutine_handle<> h) { ready_.push_back(h); }
  // Loop thread only: forget a scheduled resumption (its frame is being destroyed). Rare: O(ready).
  inline void unschedule(std::coroutine_handle<> h) noexcept { std::erase(ready_, h); }

  timer_id add_timer(clock::time_point when, std::move_only_function<void()> fn);
  // Drops the timer (its callback never runs); unknown or already fired ids are ignored.
  void cancel_timer(timer_id id);
  // Timer entries held right now, cancelled ones not yet compacted included (tests).
  inline std::size_t pending_timers() const noexcept { return timers_.size(); }
  // Coroutines resumed from the ready queue so far (tests: wake-up counts).
  inline std::uint64_t resumed() const noexcept { return resumed_; }

  // The loop's own task set: cbot::spawn() puts tasks here; the destructor cancels and drains it.
  inline detail::task_set& root() noexcept { return root_; }
  // Loop thread: asks the root and every task set registered here (scopes) to stop.
  void cancel_all() noexcept;
  // Children of the root and of every registered set that have not finished yet.
  std::size_t live_tasks() const noexcept;
  // Destroys every task still suspended (root and registered sets) without waiting: their awaiters
  // unregister themselves. The sets stay usable. Loop thread.
  void destroy_tasks() noexcept;

  // One iteration that waits at most `max_wait` for I/O or timers.
  void poll(std::chrono::milliseconds max_wait);

  // Shards: queues of jobs from the other shards, drained every iteration. Loop thread, before use.
  inline void set_inbox(std::vector<detail::spsc_queue*> in) { inbox_ = std::move(in); }
  // Shards: before sleeping, poll the inbox for up to `d` (Seastar's idle polling): a message that
  // arrives meanwhile costs no wake-up system call. 0 = sleep at once.
  inline void set_idle_poll(std::chrono::microseconds d) noexcept { idle_poll_ = d; }
  // Any thread, after pushing to one of this loop's inbox queues: wakes the loop only if it is
  // blocked waiting (no system call while it is busy).
  // Dekker with turn(): push (seq_cst store) then load the flag here; turn() stores the flag, then
  // loads the queues. All four are seq_cst, so at least one side sees the other.
  inline void wake_if_sleeping() noexcept {
    if (sleeping_.load(std::memory_order_seq_cst)) wake_platform();
  }

  // Platform handle (IOCP HANDLE / epoll fd) for the socket layer.
  inline void* native_handle() const noexcept { return native_; }

  inline static event_loop& current();
  inline static event_loop* try_current() noexcept;  // nullptr if this thread has no loop

  // Time for timers: steady_clock, or the manual clock after use_manual_time().
  inline clock::time_point now() const noexcept { return manual_ ? *manual_ : clock::now(); }
  // Tests: freeze time on this loop; from now on it only moves with advance().
  inline void use_manual_time() { manual_ = clock::now(); }
  // Tests: move manual time forward by `d`, stopping at each timer's due time in order, and run
  // due timers and ready coroutines until nothing is left to do (I/O is polled, never waited for).
  void advance(std::chrono::nanoseconds d) pre(manual_.has_value());

  // Thread pool for blocking work (DNS, DB drivers, file IO): the one given to use_pool (shards
  // share one), else the loop's own, started on first use.
  // The job posts its result back and calls blocking_returned() on this loop's thread (offload):
  // advance() waits in real time for jobs still out, as blocking work takes no virtual time.
  void submit_blocking(std::move_only_function<void()> job);
  inline void blocking_returned() noexcept { --blocking_; }
  // Before the first offload. `p` must outlive this loop.
  inline void use_pool(blocking_pool* p) noexcept { pool_ = p; }

 private:
  struct timer {
    clock::time_point when;
    timer_id id;
    std::move_only_function<void()> fn;
    // ids grow with every add_timer: equal deadlines fire in the order they were armed
    inline bool operator>(const timer& o) const { return when > o.when || (when == o.when && id > o.id); }
  };
  void compact_timers();  // drop cancelled entries once they outnumber live ones

  void run_once();
  void turn(std::chrono::milliseconds wait);  // one iteration: I/O, posted, timers, ready coroutines
  bool busy() const;                          // ready coroutines, posted work or due timers
  void wait_platform(std::chrono::milliseconds timeout);  // platform specific
  void wake_platform();                                   // platform specific
  void open_platform();                                   // platform specific
  void close_platform();                                  // platform specific
  void drain_posted();
  bool inbox_pending() const noexcept;
  void drain_inbox();
  std::chrono::milliseconds next_timeout() const;
  void fire_timers();
  friend class detail::task_set;
  inline void adopt(detail::task_set* s) { sets_.push_back(s); }
  inline void forget(detail::task_set* s) noexcept { std::erase(sets_, s); }

  void* native_ = nullptr;
  std::intptr_t wake_fd_ = -1;  // Linux eventfd for post(); unused on Windows
  bool stopped_ = false;
  std::vector<detail::spsc_queue*> inbox_;  // owned by cbot::shards
  std::chrono::microseconds idle_poll_{0};
  std::atomic<bool> sleeping_{false};
  std::uint64_t resumed_ = 0;
  // While coroutines are ready, I/O is polled before a turn once io_poll_interval coroutines have
  // been resumed since the last poll: a poll is a system call that costs more than a resumption.
  // Counted in resumptions, not turns, since one turn runs the whole ready batch (61: Tokio's
  // event_interval, one tick per task poll, from Go). Unlike Tokio, a turn is not cut at 61: with a
  // batch wider than that, I/O is polled once per batch.
  static constexpr std::uint64_t io_poll_interval = 61;
  std::uint64_t polled_at_ = 0;  // resumed_ at the last I/O poll
  std::optional<clock::time_point> manual_;  // set by use_manual_time()
  std::size_t blocking_ = 0;                 // submit_blocking jobs not yet returned
  std::atomic<bool> interrupted_{false};
  std::move_only_function<void()> interrupt_handler_;
  std::deque<std::coroutine_handle<>> ready_;
  std::vector<timer> timers_;              // min-heap on `when` (std::greater)
  std::unordered_set<timer_id> active_timers_;  // ids not fired and not cancelled
  timer_id next_timer_ = 1;

  mutable std::mutex posted_mtx_;
  std::vector<std::move_only_function<void()>> posted_;
  std::shared_ptr<detail::loop_anchor> anchor_;  // made by the first handle(), cleared first by ~event_loop

  blocking_pool* pool_ = nullptr;
  std::unique_ptr<blocking_pool> own_pool_;  // when no shared pool was given
  std::vector<detail::task_set*> sets_;  // registered sets (scopes), see task_set
  detail::task_set root_;  // drained and destroyed explicitly in ~event_loop, before the pool is joined
};

}  // namespace cbot

namespace cbot {
// The calling thread's loop. Declared here (module linkage, not exported) so that current(), which
// every awaiter calls, inlines into importers; constinit: no TLS wrapper call.
extern constinit thread_local event_loop* t_current;
[[noreturn]] void no_loop_on_thread();
}  // namespace cbot

export namespace cbot {

inline event_loop* event_loop::try_current() noexcept { return t_current; }
inline event_loop& event_loop::current() {
  if (!t_current) [[unlikely]] no_loop_on_thread();
  return *t_current;
}

// Time on the calling thread's loop (manual in tests); steady_clock::now() if the thread has no loop.
inline clock::time_point now() noexcept { return t_current ? t_current->now() : clock::now(); }

// Fire-and-forget: starts on the next loop turn; exceptions are logged, the loop keeps running.
void spawn(task<void> t);

namespace detail {
template <class F>
task<void> call_owned(F f) {  // `f` lives in this frame, so its captures outlive every suspension
  co_await f();
}
}  // namespace detail

// spawn([captures]() -> task<> { ... }): the callable is kept alive until its coroutine finishes.
// spawn(sleep(1h)): an awaiter, as a task.
template <awaitable A>
  requires std::is_void_v<await_result_t<A>>
void spawn(A a) {
  spawn(detail::as_task(std::move(a)));
}

template <class F>
  requires std::invocable<F&> && std::same_as<std::invoke_result_t<F&>, task<void>>
void spawn(F f) {
  spawn(detail::call_owned(std::move(f)));
}

namespace detail {

// An awaiter's coroutine was asked to stop: queue the interception point it stops at. The awaiter
// is not resumed; whoever owns the chain destroys it.
inline void schedule_stopped(promise_base* p) {
  auto h = stopped_unwind(p);
  // noop: the interception point runs synchronously right now (timeout's first run of its task)
  if (h && h.address() != std::noop_coroutine().address()) event_loop::current().schedule(h);
}

// yield(): back of the ready queue; a stop request stops the coroutine instead.
// The awaiters in this module are not templates: their members are `inline` on purpose (a member
// defined in a non-template class of a named module is not implicitly inline, P1779).
struct yield_awaiter {
  std::coroutine_handle<> h;
  bool stopped = false;
  bool resumed = false;
  inline yield_awaiter() noexcept = default;
  inline yield_awaiter(yield_awaiter&&) noexcept {}  // before the await only
  inline ~yield_awaiter() {
    if (h && !resumed && !stopped) event_loop::current().unschedule(h);  // a frame destroyed while queued
  }
  inline bool await_ready() const noexcept { return false; }
  template <class P>
  inline bool await_suspend(std::coroutine_handle<P> hh) {
    h = hh;
    if (stop_requested(hh)) {
      stopped = true;
      schedule_stopped(base_of(hh));
      return true;
    }
    event_loop::current().schedule(hh);
    return true;
  }
  inline void await_resume() noexcept { resumed = true; }
};

// sleep(d): a timer or a stop request, whichever comes first; d <= 0 is a yield().
struct [[nodiscard]] sleep_awaiter {
  std::chrono::milliseconds d;
  std::coroutine_handle<> h;
  promise_base* p = nullptr;
  timer_id timer = 0;
  bool fired = false;    // the timer ran
  bool stopped = false;  // a stop came first: the coroutine is never resumed
  bool resumed = false;
  stop_registration<sleep_awaiter> stop;

  inline explicit sleep_awaiter(std::chrono::milliseconds dd) noexcept : d(dd) {}
  inline sleep_awaiter(sleep_awaiter&& o) noexcept : d(o.d) {}  // before the await only
  sleep_awaiter& operator=(sleep_awaiter&&) = delete;
  inline ~sleep_awaiter() {
    if (!h || resumed || stopped) return;  // a frame destroyed while suspended here
    auto& loop = event_loop::current();
    if (d.count() <= 0)
      loop.unschedule(h);
    else
      loop.cancel_timer(timer);
  }
  inline bool await_ready() const noexcept { return false; }
  template <class P>
  inline void await_suspend(std::coroutine_handle<P> hh) {
    h = hh;
    if (stop_requested(hh)) {
      stopped = true;
      schedule_stopped(base_of(hh));
      return;
    }
    auto& loop = event_loop::current();
    if (d.count() <= 0) {
      loop.schedule(hh);
      return;
    }
    p = base_of(hh);
    timer = loop.add_timer(loop.now() + d, [this] {
      fired = true;
      h.resume();
    });
    if (auto tok = token_of(hh); tok.stop_possible()) stop.emplace(tok, stop_hook<sleep_awaiter>{this});
  }
  inline void on_stop() noexcept {
    if (fired) return;
    fired = stopped = true;
    event_loop::current().cancel_timer(timer);
    schedule_stopped(p);
  }
  inline void await_resume() noexcept {
    resumed = true;
    stop.reset();
  }
};

// stopped_as_optional(t): awaits `t`, which is an interception point for its stops.
template <class T>
struct [[nodiscard]] stopped_optional_awaiter {
  task<T> t;
  std::coroutine_handle<> h;
  bool not_started = false;  // the caller was stopped already
  bool resumed = false;

  explicit stopped_optional_awaiter(task<T> tt) noexcept : t(std::move(tt)) {}
  stopped_optional_awaiter(const stopped_optional_awaiter&) = delete;
  ~stopped_optional_awaiter() {
    if (h && !resumed && t.handle().promise().stopped) event_loop::current().unschedule(h);  // destroyed while queued
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> hh) noexcept {
    h = hh;
    if (stop_requested(hh) && !t.handle().promise().shielded) {  // stopped already: `t` never starts
      not_started = true;
      return hh;
    }
    t.handle().promise().intercept = true;
    return t.await_suspend(hh);
  }
  auto await_resume() {
    resumed = true;
    bool stopped = not_started || t.handle().promise().stopped;
    if constexpr (std::is_void_v<T>) {
      if (stopped) return false;
      t.await_resume();
      return true;
    } else {
      if (stopped) return std::optional<T>();
      return std::optional<T>(t.await_resume());
    }
  }
};

}  // namespace detail

// co_await stopped_as_optional(t): `t`'s value, or nullopt if `t` was stopped (P2300); for a
// task<void>, true or false. Exceptions still propagate. If the caller is already stopped, `t`
// does not start.
template <class T>
detail::stopped_optional_awaiter<T> stopped_as_optional(task<T> t) noexcept {
  return detail::stopped_optional_awaiter<T>(std::move(t));
}
template <awaitable A>
auto stopped_as_optional(A a) {
  return stopped_as_optional(detail::as_task(std::move(a)));
}

// A scheduling and cancellation point (Trio's checkpoint, asyncio.sleep(0)): lets every other ready
// coroutine, due timer and posted job of this loop run first; a requested stop stops the caller
// here. A loop over waits that are always ready should call it now and then.
[[nodiscard]] inline detail::yield_awaiter yield() noexcept { return {}; }

// co_await sleep(d): resumes after `d` (an awaiter, no coroutine frame); d <= 0 is yield().
[[nodiscard]] inline detail::sleep_awaiter sleep(std::chrono::milliseconds d) noexcept { return detail::sleep_awaiter(d); }
// co_await sleep_until(t): resumes at loop time `t` (now(), manual in tests); a past time is a yield().
[[nodiscard]] inline detail::sleep_awaiter sleep_until(clock::time_point t) noexcept {
  return detail::sleep_awaiter(std::chrono::ceil<std::chrono::milliseconds>(t - now()));
}

// Runs `f` on the thread pool and resumes on the loop thread with its result (or exception).
template <class F>
task<std::invoke_result_t<F>> offload(F f);

}  // namespace cbot

// ---------------------------------------------------------------------------------------------

namespace cbot::detail {

template <class T>
struct run_state {
  std::optional<std::conditional_t<std::is_void_v<T>, std::monostate, T>> value;
  std::exception_ptr exc;
  bool done = false;
  bool stopped = false;
};

// Shared state: if run() returns early (stop), the task is still owned by the loop's root set and a
// later finish writes valid memory; the loop destroys it at teardown if it never finishes.
template <class T>
task<void> drive(task<T> t, std::shared_ptr<run_state<T>> st) {
  try {
    if constexpr (std::is_void_v<T>) {
      if (co_await stopped_as_optional(std::move(t)))
        st->value.emplace();
      else
        st->stopped = true;
    } else {
      if (auto v = co_await stopped_as_optional(std::move(t)))
        st->value.emplace(std::move(*v));
      else
        st->stopped = true;
    }
  } catch (...) {
    st->exc = std::current_exception();
  }
  st->done = true;
}

// offload: shared by the waiting frame and the pool job. `f` may capture the frame by reference,
// so a frame destroyed mid-job waits for `finished` first (see the awaiter's destructor).
template <class F, class R>
struct offload_state {
  F f;
  std::conditional_t<std::is_void_v<R>, bool, std::optional<R>> result{};
  std::exception_ptr exc;
  std::coroutine_handle<> h;
  bool abandoned = false;             // the waiting frame was destroyed: do not resume it (loop thread)
  std::atomic<bool> finished{false};  // the job is done with `f` and with the loop (set after post)
};

}  // namespace cbot::detail

namespace cbot {

template <class T>
T event_loop::run(task<T> t) {
  stopped_ = false;
  auto st = std::make_shared<detail::run_state<T>>();
  root_.spawn(detail::drive(std::move(t), st));
  while (!st->done && !stopped_) run_once();
  stopped_ = false;
  if (st->exc) std::rethrow_exception(st->exc);
  if (st->stopped) throw cancelled{};  // the synchronous boundary: a stop becomes an exception here
  if constexpr (!std::is_void_v<T>) {
    if (!st->value) throw std::runtime_error("event loop stopped before task completed");
    return std::move(*st->value);
  }
}

// Not cancellable: the job runs to completion on the pool and the caller resumes after it. A frame
// destroyed while its job runs waits for the job (the job may use the frame's locals).
template <class F>
task<std::invoke_result_t<F>> offload(F f) {
  using R = std::invoke_result_t<F>;
  using state = detail::offload_state<F, R>;
  struct awaiter {
    std::shared_ptr<state> st;
    bool resumed = false;
    inline ~awaiter() {
      if (!st->h || resumed) return;
      // The frame is being destroyed while the job runs (scope or loop teardown): the job may read
      // this frame, so block until it is done. Rare and only on shutdown paths.
      st->abandoned = true;
      st->finished.wait(false, std::memory_order_acquire);
    }
    inline bool await_ready() const noexcept { return false; }
    inline void await_suspend(std::coroutine_handle<> h) {
      st->h = h;
      auto* loop = &event_loop::current();
      loop->submit_blocking([st = st, loop] {
        try {
          if constexpr (std::is_void_v<R>)
            st->f();
          else
            st->result.emplace(st->f());
        } catch (...) {
          st->exc = std::current_exception();
        }
        loop->post([st, loop] {
          loop->blocking_returned();
          if (!st->abandoned) st->h.resume();
        });
        // the last touch of the loop and of `f`'s captures: a destroyed frame may go now
        st->finished.store(true, std::memory_order_release);
        st->finished.notify_one();
      });
    }
    inline R await_resume() {
      resumed = true;
      if (st->exc) std::rethrow_exception(st->exc);
      if constexpr (!std::is_void_v<R>) return std::move(*st->result);
    }
  };
  co_return co_await awaiter{std::make_shared<state>(std::move(f))};
}

}  // namespace cbot
