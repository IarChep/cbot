module cbot.core.sync;
import std;

namespace cbot {

struct event::awaiter {
  event& ev;
  waiter w;
  std::chrono::milliseconds timeout{-1};
  bool timed_out = false;
  // a frame destroyed while suspended here must not leave a dangling waiter or timer behind
  ~awaiter() {
    if (!w.h || w.fired || timed_out) return;
    std::erase(ev.waiters_, &w);
    if (w.timer) event_loop::current().cancel_timer(w.timer);
  }
  bool await_ready() const noexcept { return ev.set_; }
  void await_suspend(std::coroutine_handle<> h) {
    w.h = h;
    ev.waiters_.push_back(&w);
    if (timeout.count() < 0) return;
    w.timer = event_loop::current().add_timer(event_loop::current().now() + timeout, [this] {
      std::erase(ev.waiters_, &w);
      timed_out = true;
      w.h.resume();
    });
  }
  bool await_resume() const noexcept { return ev.set_ || w.fired; }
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
  // ownership passes straight to the next waiter
  auto h = waiters_.front();
  waiters_.pop_front();
  event_loop::current().schedule(h);
}

}  // namespace cbot
