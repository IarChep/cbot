module cbot.core.scope;
import std;
import cbot.log;

namespace cbot {

namespace {
}  // namespace

struct scope::join_awaiter {
  scope& s;
  bool& joiner_cancelled;
  std::coroutine_handle<> h;
  bool resumed = false;
  detail::stop_registration<join_awaiter> stop;

  ~join_awaiter() {
    if (h && !resumed && s.joiner_ == h) s.joiner_ = {};
  }
  bool await_ready() const noexcept { return s.active() == 0; }
  template <class P>
  void await_suspend(std::coroutine_handle<P> hh) {
    h = hh;
    s.joiner_ = hh;
    if (auto tok = detail::token_of(hh); tok.stop_possible()) stop.emplace(tok, detail::stop_hook<join_awaiter>{this});
  }
  // The joiner is cancelled: cancel the children and keep waiting for them to unwind.
  void on_stop() noexcept {
    joiner_cancelled = true;
    s.request_stop();
  }
  void await_resume() noexcept {
    resumed = true;
    stop.reset();
  }
};

scope::scope(errors e) : policy_(e) {
  set_.on_error = [this](std::exception_ptr ex) {
    if (policy_ == errors::log) {
      log::exception(ex);
      return;
    }
    if (!first_) {
      first_ = ex;
      set_.request_stop();
    }
  };
  set_.on_empty = [this] {
    if (auto h = std::exchange(joiner_, {})) event_loop::current().schedule(h);
  };
}

scope::~scope() {
  if (set_.active() > 0) {
    if (!set_.stop_requested())  // after request_stop(), destroying the children is the caller's choice
      log::warn("scope destroyed with {} running task(s): cancelling them (join() the scope first)", set_.active());
    set_.request_stop();
    set_.destroy_all();
  }
}

void scope::spawn(task<void> t) { set_.spawn(std::move(t)); }

task<void> scope::join() { return detail::shield(join_body()); }

task<void> scope::join_body() {
  bool joiner_cancelled = false;
  co_await join_awaiter{*this, joiner_cancelled};
  if (auto e = std::exchange(first_, nullptr)) std::rethrow_exception(e);
  if (joiner_cancelled) co_await just_stopped();
}

}  // namespace cbot
