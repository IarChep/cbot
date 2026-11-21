// Structured concurrency: a scope owns the tasks spawned into it, hands them its stop token and
// waits for all of them (spec phase 4, part A.2).
export module cbot.core.scope;
import std;
export import cbot.core.sync;

export namespace cbot {

//   co_await scope::run([&](scope& s) -> task<> {
//     s.spawn(download(a));
//     s.spawn(download(b));
//   });  // waits for both; the first error cancels the rest and is rethrown
class scope {
 public:
  enum class errors {
    propagate,  // the first failure stops the scope and join() rethrows it
    log,        // failures are logged; the scope keeps going
  };

  explicit scope(errors e = errors::propagate);
  // Children still running are cancelled and destroyed (logged as a warning): join() first.
  ~scope();
  scope(const scope&) = delete;
  scope& operator=(const scope&) = delete;

  // Starts `t` on the next loop turn with this scope's stop token.
  void spawn(task<void> t);
  // s.spawn(sleep(1h)): an awaiter, as a task.
  template <awaitable A>
    requires std::is_void_v<await_result_t<A>>
  void spawn(A a) {
    spawn(detail::as_task(std::move(a)));
  }
  // Waits until every child finished. If the joining coroutine is stopped, the children are
  // stopped too and join() still waits for them, then stops the joiner. A stopped child is not a
  // failure. join() starts even when the joiner is already stopped (it is shielded).
  task<void> join();
  // Asks every child to stop: their waits stop them. Loop thread only.
  inline void request_stop() noexcept { set_.request_stop(); }
  inline stop_token token() noexcept { return set_.token(); }
  inline std::size_t active() const noexcept { return set_.active(); }

  // Runs f(scope&) and joins the scope. A stopped caller or body stops the scope, waits for the
  // children and only then stops the caller (the children never outlive this frame).
  template <class F>
  static task<void> run(F f);

 private:
  struct join_awaiter;
  task<void> join_body();
  detail::task_set set_;
  errors policy_;
  std::exception_ptr first_;
  std::coroutine_handle<> joiner_;
};

}  // namespace cbot

namespace cbot::detail {

// Forwards a stop request of an outer token to a scope.
struct scope_link {
  scope* s;
  inline void operator()() noexcept { s->request_stop(); }
};

}  // namespace cbot::detail

export namespace cbot {

template <class F>
task<void> scope::run(F f) {
  scope s;
  auto outer = co_await this_stop_token();
  std::optional<stop_callback<detail::scope_link>> link;
  if (outer.stop_possible()) link.emplace(outer, detail::scope_link{&s});
  std::exception_ptr body_error;
  bool body_stopped = false;
  try {
    body_stopped = !co_await stopped_as_optional(f(s));
  } catch (...) {
    body_error = std::current_exception();
  }
  if (body_error || body_stopped) s.request_stop();
  co_await s.join();  // rethrows the first child failure; a stopped caller is stopped there
  if (body_error) std::rethrow_exception(body_error);
  if (body_stopped) co_await just_stopped();
}

}  // namespace cbot

// ---- combinators on scopes -------------------------------------------------------------------

export namespace cbot {

// timeout() ran out before the task finished.
struct timeout_error : std::exception {
  inline const char* what() const noexcept override { return "timeout"; }
};

}  // namespace cbot

namespace cbot::detail {

// A task<void> result is std::monostate.
template <class T>
using slot = std::conditional_t<std::is_void_v<T>, std::monostate, T>;

// when_all child: stores the result; a failure goes to the scope, which stops the rest; a stopped
// child stops the others (P2300 when_all).
template <class T>
task<void> fill_all(task<T> t, std::optional<slot<T>>& out, scope& s) {
  if constexpr (std::is_void_v<T>) {
    if (co_await stopped_as_optional(std::move(t)))
      out.emplace();
    else
      s.request_stop();
  } else {
    if (auto v = co_await stopped_as_optional(std::move(t)))
      out.emplace(std::move(*v));
    else
      s.request_stop();
  }
}

template <class V>
struct any_state {
  std::optional<V> value;
  std::exception_ptr error;
  bool done = false;
};

// when_any child: the first to finish, with a value or a failure, records it and stops the rest.
template <std::size_t I, class T, class V>
task<void> race(task<T> t, any_state<V>& st, scope& s) {
  std::exception_ptr err;
  std::optional<slot<T>> v;
  try {
    if constexpr (std::is_void_v<T>) {
      co_await std::move(t);
      v.emplace();
    } else {
      v.emplace(co_await std::move(t));
    }
  } catch (...) {
    err = std::current_exception();
  }
  if (st.done) co_return;  // a later finisher: ignored (the stopped ones never get here)
  st.done = true;
  if (err)
    st.error = err;
  else
    st.value.emplace(std::in_place_index<I>, std::move(*v));
  s.request_stop();
}

}  // namespace cbot::detail

export namespace cbot {

// Runs every task at once in a scope and waits for all. The first failure stops the others,
// waits for them and is rethrown; a stopped child stops the others and then the caller.
template <class... T>
task<std::tuple<detail::slot<T>...>> when_all(task<T>... ts) {
  std::tuple<std::optional<detail::slot<T>>...> slots;
  std::tuple<task<T>...> tasks(std::move(ts)...);
  scope s;
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (s.spawn(detail::fill_all(std::move(std::get<I>(tasks)), std::get<I>(slots), s)), ...);
  }(std::index_sequence_for<T...>{});
  co_await s.join();  // a stopped caller stops the children; the first failure is rethrown
  // an empty slot without a failure: a child was stopped
  if (!std::apply([](auto&... o) { return (o.has_value() && ...); }, slots)) co_await just_stopped();
  co_return [&]<std::size_t... I>(std::index_sequence<I...>) {
    return std::tuple<detail::slot<T>...>(std::move(*std::get<I>(slots))...);
  }(std::index_sequence_for<T...>{});
}

template <class T>
task<std::vector<T>> when_all(std::vector<task<T>> ts) {
  std::vector<std::optional<T>> slots(ts.size());
  scope s;
  for (std::size_t i = 0; i < ts.size(); ++i) s.spawn(detail::fill_all(std::move(ts[i]), slots[i], s));
  co_await s.join();
  if (!std::ranges::all_of(slots, [](auto& v) { return v.has_value(); })) co_await just_stopped();
  std::vector<T> out;
  out.reserve(slots.size());
  for (auto& v : slots) out.push_back(std::move(*v));
  co_return out;
}

inline task<void> when_all(std::vector<task<void>> ts) {
  std::vector<std::optional<std::monostate>> slots(ts.size());
  scope s;
  for (std::size_t i = 0; i < ts.size(); ++i) s.spawn(detail::fill_all(std::move(ts[i]), slots[i], s));
  co_await s.join();
  if (!std::ranges::all_of(slots, [](auto& v) { return v.has_value(); })) co_await just_stopped();
}

// Runs every task at once; the first to finish decides: its value (at its argument index), or its
// failure rethrown. The others are stopped and awaited before this returns. If every task is
// stopped, the caller is stopped.
template <class... T>
  requires(sizeof...(T) > 0)
task<std::variant<detail::slot<T>...>> when_any(task<T>... ts) {
  using V = std::variant<detail::slot<T>...>;
  detail::any_state<V> st;
  std::tuple<task<T>...> tasks(std::move(ts)...);
  scope s;
  [&]<std::size_t... I>(std::index_sequence<I...>) {
    (s.spawn(detail::race<I>(std::move(std::get<I>(tasks)), st, s)), ...);
  }(std::index_sequence_for<T...>{});
  co_await s.join();
  if (st.error) std::rethrow_exception(st.error);
  if (!st.value) co_await just_stopped();
  co_return std::move(*st.value);
}

namespace detail {

// timeout(d, t) as an awaiter (no frame, no scope). `t` starts right in await_suspend, with its own
// stop source. If it completes there, that is all: no timer, no registration (Tokio's timeout polls
// the operation first too). If it suspends, a timer is armed and a stop of the caller is forwarded
// to `t`'s source. On the deadline `t` is asked to stop, not destroyed: a frame destroyed while it
// waits in offload would block the shard until the job ends.
template <class T>
class [[nodiscard]] timeout_awaiter {
 public:
  timeout_awaiter(std::chrono::milliseconds d, task<T> t) noexcept : d_(d), t_(std::move(t)) {}
  timeout_awaiter(timeout_awaiter&& o) noexcept : d_(o.d_), t_(std::move(o.t_)) {}  // before the await only
  timeout_awaiter& operator=(timeout_awaiter&&) = delete;
  ~timeout_awaiter() {
    if (!h_ || resumed_) return;  // destroyed while suspended here (its chain was stopped, or torn down)
    auto& loop = event_loop::current();
    if (armed_ && !expired_) loop.cancel_timer(timer_);
    if (t_.handle().promise().stopped) loop.unschedule(h_);  // the deadline queued the caller
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<P> hh) {
    if (stop_requested(hh)) {  // a stopped caller does not start `t`
      auto r = stopped_unwind(base_of(hh));
      return r ? r : std::noop_coroutine();
    }
    h_ = hh;
    auto& p = t_.handle().promise();
    p.stop = src_.get_token();
    p.parent = base_of(hh);
    p.continuation = std::noop_coroutine();
    p.intercept = true;  // while it runs here, a stop of `t` (it stops itself) lands on `t`
    t_.handle().resume();
    if (p.stopped) {  // it stopped itself: the caller stops too
      auto r = stopped_unwind(base_of(hh));
      return r ? r : std::noop_coroutine();
    }
    if (t_.handle().done()) return hh;  // the fast path: done, nothing armed
    p.intercept = false;  // from now on a stop goes up through the caller, as for any await
    p.continuation = hh;
    auto& loop = event_loop::current();
    timer_ = loop.add_timer(loop.now() + d_, [this] { expire(); });
    armed_ = true;
    if (auto tok = token_of(hh); tok.stop_possible()) link_.emplace(tok, forward{&src_});
    return std::noop_coroutine();
  }
  T await_resume() {
    resumed_ = true;
    link_.reset();
    auto& p = t_.handle().promise();
    if (armed_ && !expired_) event_loop::current().cancel_timer(timer_);
    if (p.stopped) throw timeout_error{};  // only the deadline intercepts a stop after the start
    return t_.await_resume();
  }

 private:
  struct forward {
    stop_source* s;
    void operator()() noexcept { s->request_stop(); }
  };
  void expire() noexcept {
    expired_ = true;
    // The caller's stop came first (`t` is in a wait that cannot be stopped, such as offload): it
    // stays a stop of the caller, not a timeout_error.
    if (src_.stop_requested()) return;
    t_.handle().promise().intercept = true;  // the stop it asks for lands here, not at the caller's
    src_.request_stop();
  }

  std::chrono::milliseconds d_;
  stop_source src_;  // declared before t_: t_'s frames hold its token and callbacks
  task<T> t_;
  std::coroutine_handle<> h_;
  timer_id timer_ = 0;
  bool armed_ = false;
  bool expired_ = false;
  bool resumed_ = false;
  std::optional<stop_callback<forward>> link_;  // the caller's token -> src_
};

}  // namespace detail

// co_await timeout(d, t): `t`'s value, or timeout_error once `d` has passed (`t` is then asked to
// stop; if it still produces a value, that value is returned, as Trio's fail_after; a wait that
// cannot be stopped, such as offload, runs to its end first). A stopped caller stops `t` and is
// stopped with it. An awaiter: no coroutine frame; if `t` completes at once, no timer either.
template <class T>
detail::timeout_awaiter<T> timeout(std::chrono::milliseconds d, task<T> t) noexcept {
  return detail::timeout_awaiter<T>(d, std::move(t));
}

// The combinators take awaiters (sleep(), event::wait()) as well as tasks: when_any(t, sleep(d)).
template <class... A>
  requires((awaitable<A> || detail::is_task_v<A>) && ...) && (awaitable<A> || ...)
auto when_all(A... as) {
  return when_all(detail::to_task(std::move(as))...);
}
template <class... A>
  requires((awaitable<A> || detail::is_task_v<A>) && ...) && (awaitable<A> || ...)
auto when_any(A... as) {
  return when_any(detail::to_task(std::move(as))...);
}
template <awaitable A>
auto timeout(std::chrono::milliseconds d, A a) {
  return timeout(d, detail::as_task(std::move(a)));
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
