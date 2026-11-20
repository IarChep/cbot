module cbot.core.scope;
import std;
import cbot.log;

namespace cbot {

namespace {
bool is_cancelled(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const cancelled&) {
    return true;
  } catch (...) {
    return false;
  }
}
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
    if (is_cancelled(ex)) return;
    if (policy_ == errors::log) {
      try {
        std::rethrow_exception(ex);
      } catch (...) {
        log::exception(std::current_exception());
      }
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

task<void> scope::join() {
  bool joiner_cancelled = false;
  co_await join_awaiter{*this, joiner_cancelled};
  if (auto e = std::exchange(first_, nullptr)) std::rethrow_exception(e);
  if (joiner_cancelled) throw cancelled{};
}

}  // namespace cbot
