module cbot.core.loop;
import std;
import cbot.log;

namespace cbot {

thread_local event_loop* t_current = nullptr;

namespace {

// Coroutine that owns itself and is destroyed at completion. Used by spawn().
struct detached {
  struct promise_type {
    detached get_return_object() noexcept { return {}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept { log::exception(std::current_exception()); }
  };
};

detached run_detached(task<void> t) { co_await std::move(t); }

}  // namespace

event_loop::event_loop() {
  if (t_current) throw std::logic_error("one event_loop per thread");
  open_platform();
  t_current = this;
}

event_loop::~event_loop() {
  pool_.clear();  // join workers before the queue they use goes away
  close_platform();
  t_current = nullptr;
}

event_loop& event_loop::current() {
  if (!t_current) throw std::logic_error("no event_loop on this thread");
  return *t_current;
}

void event_loop::post(std::move_only_function<void()> fn) {
  {
    std::lock_guard lock(posted_mtx_);
    posted_.push_back(std::move(fn));
  }
  wake_platform();
}

void event_loop::drain_posted() {
  std::vector<std::move_only_function<void()>> batch;
  {
    std::lock_guard lock(posted_mtx_);
    batch.swap(posted_);
  }
  for (auto& fn : batch) fn();
}

timer_id event_loop::add_timer(clock::time_point when, std::move_only_function<void()> fn) {
  auto id = next_timer_++;
  timers_.push(timer{when, id, std::move(fn)});
  return id;
}

std::chrono::milliseconds event_loop::next_timeout() const {
  if (!ready_.empty()) return std::chrono::milliseconds(0);
  if (timers_.empty()) return std::chrono::milliseconds(-1);  // infinite
  if (manual_) return std::chrono::milliseconds(0);  // manual time never passes by itself: poll, do not sleep
  auto d = std::chrono::ceil<std::chrono::milliseconds>(timers_.top().when - now());
  return std::max(d, std::chrono::milliseconds(0));
}

void event_loop::fire_timers() {
  auto t = now();
  while (!timers_.empty() && timers_.top().when <= t) {
    auto fn = std::move(timers_.top().fn);
    auto id = timers_.top().id;
    timers_.pop();
    if (cancelled_.erase(id)) continue;
    fn();
  }
}

clock::time_point now() noexcept { return t_current ? t_current->now() : clock::now(); }

void event_loop::run_once() { turn(next_timeout()); }

bool event_loop::busy() const {
  if (!ready_.empty() || (!timers_.empty() && timers_.top().when <= now())) return true;
  std::lock_guard lock(const_cast<std::mutex&>(posted_mtx_));
  return !posted_.empty();
}

void event_loop::advance(std::chrono::nanoseconds d) {
  if (!manual_) throw std::logic_error("event_loop::advance needs use_manual_time()");
  auto target = *manual_ + std::chrono::duration_cast<clock::duration>(d);
  for (;;) {
    while (busy()) turn(std::chrono::milliseconds(0));
    if (timers_.empty() || timers_.top().when > target) break;
    *manual_ = std::max(*manual_, timers_.top().when);  // step to the next due timer, in order
  }
  *manual_ = target;
  while (busy()) turn(std::chrono::milliseconds(0));
}

void event_loop::turn(std::chrono::milliseconds wait) {
  wait_platform(wait);
  if (interrupted_.exchange(false)) {
    if (interrupt_handler_) {
      auto handler = std::exchange(interrupt_handler_, nullptr);  // one-shot: the next interrupt stops
      handler();
    } else {
      stopped_ = true;
      return;
    }
  }
  drain_posted();
  fire_timers();
  // only what is ready now; anything scheduled while running waits for the next turn
  for (auto n = ready_.size(); n > 0 && !ready_.empty(); --n) {
    auto h = ready_.front();
    ready_.pop_front();
    h.resume();
  }
}

void event_loop::start_pool() {
  unsigned n = std::max(2u, std::thread::hardware_concurrency());
  for (unsigned i = 0; i < n; ++i) {
    pool_.emplace_back([this](std::stop_token st) {
      for (;;) {
        std::move_only_function<void()> job;
        {
          std::unique_lock lock(pool_mtx_);
          if (!pool_cv_.wait(lock, st, [&] { return !pool_jobs_.empty(); })) return;
          job = std::move(pool_jobs_.front());
          pool_jobs_.pop_front();
        }
        job();
      }
    });
  }
}

void event_loop::submit_blocking(std::move_only_function<void()> job) {
  if (pool_.empty()) start_pool();
  {
    std::lock_guard lock(pool_mtx_);
    pool_jobs_.push_back(std::move(job));
  }
  pool_cv_.notify_one();
}

void spawn(task<void> t) {
  auto holder = std::make_shared<task<void>>(std::move(t));
  event_loop::current().add_timer(event_loop::current().now(), [holder] { run_detached(std::move(*holder)); });
}

task<void> sleep(std::chrono::milliseconds d) {
  struct awaiter {
    std::chrono::milliseconds d;
    bool await_ready() const noexcept { return d.count() <= 0; }
    void await_suspend(std::coroutine_handle<> h) {
      event_loop::current().add_timer(event_loop::current().now() + d, [h] { h.resume(); });
    }
    void await_resume() noexcept {}
  };
  co_await awaiter{d};
}

}  // namespace cbot
