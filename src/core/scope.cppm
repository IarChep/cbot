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
  // Waits until every child finished. If the joining coroutine is cancelled, the children are
  // cancelled too and join() still waits for them, then throws cancelled. A child ending in
  // cancelled is not a failure.
  task<void> join();
  // Asks every child to stop: their waits throw cancelled. Loop thread only.
  void request_stop() noexcept { set_.request_stop(); }
  std::stop_token token() const noexcept { return set_.token(); }
  std::size_t active() const noexcept { return set_.active(); }

  // Runs f(scope&) and joins the scope; cancelling the caller cancels the scope.
  template <class F>
  static task<void> run(F f);

 private:
  struct join_awaiter;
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
  void operator()() noexcept { s->request_stop(); }
};

}  // namespace cbot::detail

export namespace cbot {

template <class F>
task<void> scope::run(F f) {
  scope s;
  auto outer = co_await this_stop_token();
  std::optional<std::stop_callback<detail::scope_link>> link;
  if (outer.stop_possible()) link.emplace(outer, detail::scope_link{&s});
  std::exception_ptr body_error;
  try {
    co_await f(s);
  } catch (...) {
    body_error = std::current_exception();
    s.request_stop();
  }
  co_await s.join();  // rethrows the first child failure
  if (body_error) std::rethrow_exception(body_error);
}

}  // namespace cbot
