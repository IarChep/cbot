// from_callback (spec G.2, plan 4e task 1): a callback API as an awaitable. start(resume) runs at once
// on the waiter's thread; resume(value), resume() for void, or resume.fail(e) may be called from any
// thread, once; the waiter always goes on on its own loop thread. As Tokio's oneshot: the waiter is the
// receiver, every copy of `resume` one sender handle.
//   int n = co_await cbot::from_callback<int>([&](cbot::resume_fn<int> r) { lib.count_async(q, r); });
// - a second call is refused: resume returns false (also when the waiter was stopped or its loop is
//   gone: the value is dropped, nothing is touched);
// - the last copy of `resume` destroyed uncalled fails the waiter with cbot::error ("dropped without
//   being called"), so a lost callback never hangs it;
// - the wait is stoppable (a cancelled handler, timeout()): a later value is dropped.
export module cbot.core.callback;
import std;
import cbot.error;
import cbot.core.task;
import cbot.core.loop;

export namespace cbot {

template <class R>
class resume_fn;

namespace detail {

template <class R>
struct callback_state {
  loop_handle loop;
  std::atomic<bool> delivered{false};  // one winner among the resume calls
  std::atomic<bool> abandoned{false};  // the waiter stopped or its frame went (set on the loop thread)
  std::conditional_t<std::is_void_v<R>, bool, std::optional<R>> value{};  // written by the winner only
  std::exception_ptr error;
  std::coroutine_handle<> h;  // loop thread
};

// Wakes the waiter on its loop thread; false if refused (called before, waiter gone, loop gone).
template <class R, class Set>
bool deliver(const std::shared_ptr<callback_state<R>>& st, Set set) {
  if (st->abandoned.load(std::memory_order_acquire)) return false;
  if (st->delivered.exchange(true, std::memory_order_acq_rel)) return false;
  set(*st);  // published to the loop thread by post's mutex
  return st->loop.post([st] {
    if (st->abandoned.load(std::memory_order_relaxed)) return;
    if (auto h = std::exchange(st->h, {})) h.resume();
  });
}

// Shared by the copies of one resume_fn: the last one destroyed uncalled fails the waiter.
template <class R>
struct callback_token {
  std::shared_ptr<callback_state<R>> st;
  ~callback_token() {
    (void)deliver<R>(st, [](callback_state<R>& s) {
      s.error = std::make_exception_ptr(cbot::error("from_callback: the callback was dropped without being called"));
    });
  }
};

template <class R, class F>
struct callback_awaiter {
  std::shared_ptr<callback_state<R>> st;
  F start;
  promise_base* p = nullptr;
  std::exception_ptr start_error;  // start itself threw
  bool stopped = false;
  bool resumed = false;
  stop_registration<callback_awaiter> stop;

  callback_awaiter(F f) : st(std::make_shared<callback_state<R>>()), start(std::move(f)) {}
  callback_awaiter(callback_awaiter&& o) noexcept : st(std::move(o.st)), start(std::move(o.start)) {}  // before the await only
  callback_awaiter& operator=(callback_awaiter&&) = delete;
  ~callback_awaiter() {
    if (st && !resumed) st->abandoned.store(true, std::memory_order_release);  // a frame destroyed while waiting
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  bool await_suspend(std::coroutine_handle<P> hh) {
    if (stop_requested(hh)) {
      stopped = true;
      st->abandoned.store(true, std::memory_order_release);
      schedule_stopped(base_of(hh));
      return true;
    }
    st->h = hh;
    st->loop = event_loop::current().handle();
    p = base_of(hh);
    try {
      start(resume_fn<R>(std::make_shared<callback_token<R>>(st)));
    } catch (...) {
      st->abandoned.store(true, std::memory_order_release);  // a resume that start passed on is refused
      st->h = {};
      start_error = std::current_exception();
      return false;
    }
    if (auto tok = token_of(hh); tok.stop_possible()) stop.emplace(tok, stop_hook<callback_awaiter>{this});
    return true;
  }
  void on_stop() noexcept {
    if (st->delivered.load(std::memory_order_acquire)) return;  // a value (or the drop error) is on its way: it wins
    stopped = true;
    st->abandoned.store(true, std::memory_order_release);
    st->h = {};
    schedule_stopped(p);
  }
  R await_resume() {
    resumed = true;
    stop.reset();
    if (start_error) std::rethrow_exception(start_error);
    if (st->error) std::rethrow_exception(st->error);
    if constexpr (!std::is_void_v<R>) return std::move(*st->value);
  }
};

}  // namespace detail

// What start() gets: copyable, callable from any thread, once (see the module comment).
template <class R>
class resume_fn {
 public:
  using value_type = std::conditional_t<std::is_void_v<R>, std::monostate, R>;  // (no `void` parameter)
  bool operator()(value_type v) const
    requires(!std::is_void_v<R>)
  {
    return detail::deliver<R>(t_->st, [&v](detail::callback_state<R>& s) { s.value.emplace(std::move(v)); });
  }
  bool operator()() const
    requires std::is_void_v<R>
  {
    return detail::deliver<R>(t_->st, [](detail::callback_state<R>& s) { s.value = true; });
  }
  bool fail(std::exception_ptr e) const {
    return detail::deliver<R>(t_->st, [&e](detail::callback_state<R>& s) { s.error = std::move(e); });
  }

 private:
  template <class, class>
  friend struct detail::callback_awaiter;
  explicit resume_fn(std::shared_ptr<detail::callback_token<R>> t) noexcept : t_(std::move(t)) {}
  std::shared_ptr<detail::callback_token<R>> t_;
};

// co_await from_callback<R>([](cbot::resume_fn<R> resume) { ...; resume(value); }) — see above.
template <class R, class F>
  requires std::invocable<F&, resume_fn<R>>
task<R> from_callback(F start) {
  co_return co_await detail::callback_awaiter<R, F>(std::move(start));
}

}  // namespace cbot
