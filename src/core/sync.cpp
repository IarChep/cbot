module cbot.core.sync;
import std;

namespace cbot {

void event::set() {
  set_ = true;
  auto& loop = event_loop::current();
  for (auto* w : std::exchange(waiters_, {})) {
    w->fired = true;
    if (w->timer) loop.cancel_timer(w->timer);
    loop.schedule(w->h);
  }
}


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
