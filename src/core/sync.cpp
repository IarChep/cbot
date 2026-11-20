module cbot.core.sync;
import std;

namespace cbot {

struct event::awaiter {
  event& ev;
  waiter w;
  std::chrono::milliseconds timeout{-1};
  detail::promise_base* p = nullptr;
  bool timed_out = false;
  bool stopped = false;  // never resumed: the chain is destroyed by its interception point
  bool resumed = false;
  detail::stop_registration<awaiter> stop;

  // a frame destroyed while suspended here must not leave a waiter, a timer or a queued resume behind
  ~awaiter() {
    if (!w.h || resumed || stopped) return;
    auto& loop = event_loop::current();
    if (w.fired) {
      loop.unschedule(w.h);  // set() already queued the resume
      return;
    }
    std::erase(ev.waiters_, &w);
    if (w.timer) loop.cancel_timer(w.timer);
  }
  bool await_ready() const noexcept { return false; }  // a set event still checks the stop token
  template <class P>
  bool await_suspend(std::coroutine_handle<P> h) {
    if (detail::stop_requested(h)) {
      w.h = h;
      stopped = true;
      detail::schedule_stopped(detail::base_of(h));
      return true;
    }
    if (ev.set_) return false;
    w.h = h;
    p = detail::base_of(h);
    ev.waiters_.push_back(&w);
    if (timeout.count() >= 0) {
      auto& loop = event_loop::current();
      w.timer = loop.add_timer(loop.now() + timeout, [this] {
        std::erase(ev.waiters_, &w);
        timed_out = true;
        w.h.resume();
      });
    }
    if (auto tok = detail::token_of(h); tok.stop_possible()) stop.emplace(tok, detail::stop_hook<awaiter>{this});
    return true;
  }
  void on_stop() noexcept {
    if (w.fired || timed_out || stopped) return;
    auto& loop = event_loop::current();
    std::erase(ev.waiters_, &w);
    if (w.timer) loop.cancel_timer(w.timer);
    stopped = true;
    detail::schedule_stopped(p);
  }
  bool await_resume() noexcept {
    resumed = true;
    stop.reset();
    return ev.set_ || w.fired;
  }
};

void event::set() {
  set_ = true;
  auto& loop = event_loop::current();
  for (auto* w : std::exchange(waiters_, {})) {
    w->fired = true;
    if (w->timer) loop.cancel_timer(w->timer);
    loop.schedule(w->h);
  }
}

task<void> event::wait() { co_await awaiter{*this, {}}; }

task<bool> event::wait(std::chrono::milliseconds timeout) { co_return co_await awaiter{*this, {}, timeout}; }

void async_mutex::unlock() {
  if (waiters_.empty()) {
    locked_ = false;
    return;
  }
  auto* w = waiters_.front();  // ownership passes straight to the next waiter
  waiters_.pop_front();
  w->finish(lock_awaiter::outcome::granted, true);
}

void semaphore::release() {
  if (waiters_.empty()) {
    ++count_;
    return;
  }
  auto* w = waiters_.front();
  waiters_.pop_front();
  w->finish(acquire_awaiter::outcome::granted, true);
}

void semaphore::close() {
  closed_ = true;
  for (auto* w : std::exchange(waiters_, {})) w->finish(acquire_awaiter::outcome::closed, true);
}

}  // namespace cbot
