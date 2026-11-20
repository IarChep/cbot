module cbot.core.loop;
import std;
import cbot.log;

namespace cbot {

thread_local event_loop* t_current = nullptr;

#ifdef CBOT_CHAOS
// Test builds: CBOT_TEST_SHUFFLE=<seed> runs each turn's ready coroutines in a random order (Trio
// shuffles its run batches the same way), to catch code that depends on an order cbot does not
// promise. Compiled into debug builds only (lib/CMakeLists.txt), never into release.
std::optional<std::mt19937_64>& chaos_rng() {
  thread_local std::optional<std::mt19937_64> rng = [] -> std::optional<std::mt19937_64> {
    auto* seed = std::getenv("CBOT_TEST_SHUFFLE");
    if (!seed || !*seed) return std::nullopt;
    auto thread = std::hash<std::thread::id>{}(std::this_thread::get_id());
    return std::mt19937_64(std::strtoull(seed, nullptr, 10) ^ thread);
  }();
  return rng;
}
#endif

namespace {

// A task_set child: awaits one task, then reports to its set, which destroys it. It is an
// interception point: a stopped task ends the child normally (a stop is not a failure).
struct child {
  struct promise_type : detail::task_node {
    detail::task_set* owner = nullptr;
    std::exception_ptr exc;
    std::stop_token stop;  // the set's; task::await_suspend hands it down to the awaited task
    child get_return_object() noexcept { return {std::coroutine_handle<promise_type>::from_promise(*this)}; }
    std::suspend_always initial_suspend() noexcept { return {}; }
    struct final_awaiter {
      bool await_ready() noexcept { return false; }
      void await_suspend(std::coroutine_handle<promise_type> h) noexcept {
        h.promise().owner->finished(&h.promise(), h.promise().exc);  // destroys this frame
      }
      void await_resume() noexcept {}
    };
    final_awaiter final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept { exc = std::current_exception(); }
  };
  std::coroutine_handle<promise_type> h;
};

// Awaits the task and hands its exception to the child's promise without rethrowing it. A stop of
// the task resumes the child here with no exception; the child then destroys the stopped chain.
struct take_outcome {
  task<void>& t;
  std::exception_ptr* slot = nullptr;
  bool await_ready() const noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<child::promise_type> h) noexcept {
    slot = &h.promise().exc;
    t.handle().promise().intercept = true;  // a stop of the task resumes this child
    return t.await_suspend(h);  // continuation and stop token, as co_await t would
  }
  void await_resume() noexcept { *slot = std::exchange(t.handle().promise().exc, nullptr); }
};

child drive_child(task<void> t) { co_await take_outcome{t}; }

// sleep(): a timer, or a stop request, whichever comes first.
struct sleep_awaiter {
  std::chrono::milliseconds d;
  std::coroutine_handle<> h;
  detail::promise_base* p = nullptr;
  timer_id timer = 0;
  bool fired = false;    // the timer ran or a stop was requested
  bool stopped = false;  // ...and it was the stop: the coroutine is never resumed
  bool resumed = false;
  detail::stop_registration<sleep_awaiter> stop;
  sleep_awaiter(std::chrono::milliseconds dd) : d(dd) {}
  ~sleep_awaiter() {
    if (!h || resumed || stopped) return;  // frame destroyed while suspended here
    event_loop::current().cancel_timer(timer);
  }
  bool await_ready() const noexcept { return d.count() <= 0; }
  template <class P>
  void await_suspend(std::coroutine_handle<P> hh) {
    h = hh;
    p = detail::base_of(hh);
    auto& loop = event_loop::current();
    timer = loop.add_timer(loop.now() + d, [this] {
      fired = true;
      h.resume();
    });
    if (auto tok = detail::token_of(hh); tok.stop_possible()) stop.emplace(tok, detail::stop_hook<sleep_awaiter>{this});
  }
  void on_stop() noexcept {
    if (fired) return;
    fired = stopped = true;
    event_loop::current().cancel_timer(timer);
    detail::schedule_stopped(p);
  }
  void await_resume() noexcept {
    resumed = true;
    stop.reset();
  }
};

void log_unless_cancelled(std::exception_ptr e) {
  if (!is_cancelled(e)) log::exception(e);
}

}  // namespace

namespace detail {

task_set::~task_set() {
  if (loop_) loop_->forget(this);  // the root is not in the list: a no-op
  destroy_all();
}

void task_set::spawn(task<void> t) {
  auto& loop = event_loop::current();
  if (loop_ != &loop) {  // first spawn, or the set moved to a new loop (the old one is gone)
    if (loop_) loop_->forget(this);
    loop.adopt(this);
    loop_ = &loop;
  }
  auto c = drive_child(std::move(t));
  c.h.promise().owner = this;
  c.h.promise().stop = src_.get_token();
  c.h.promise().frame = c.h.address();
  link(&c.h.promise());
  event_loop::current().schedule(c.h);
}

void task_set::finished(task_node* n, std::exception_ptr e) noexcept {
  unlink(n);
  std::coroutine_handle<>::from_address(n->frame).destroy();  // n goes with the frame
  try {
    if (e && on_error) on_error(e);
    if (count_ == 0 && on_empty) on_empty();
  } catch (...) {
    log::exception(std::current_exception());
  }
}

void task_set::destroy_all() noexcept {
  while (first_) {
    auto* n = first_;
    unlink(n);
    auto h = std::coroutine_handle<>::from_address(n->frame);
    if (t_current) t_current->unschedule(h);  // a child that never started is still queued
    h.destroy();                               // awaiters in the chain unregister in their destructors
  }
}

// ---- spsc_queue ------------------------------------------------------------------------------

struct spsc_queue::block {
  static constexpr std::size_t size = 256;
  std::array<job, size> slots;
  alignas(64) std::atomic<std::size_t> written{0};  // slots published to the consumer
  std::atomic<block*> next{nullptr};                // published after next_owner is set
  std::unique_ptr<block> next_owner;
  alignas(64) std::size_t read = 0;                 // consumer only
};

spsc_queue::spsc_queue() : head_(std::make_unique<block>()), tail_(head_.get()) {}

spsc_queue::~spsc_queue() {
  while (head_) head_ = std::move(head_->next_owner);  // iterative: no recursion over a long chain
}

void spsc_queue::push(job j) {
  if (tail_pos_ == block::size) {
    tail_->next_owner = std::make_unique<block>();
    auto* b = tail_->next_owner.get();
    tail_->next.store(b, std::memory_order_seq_cst);
    tail_ = b;
    tail_pos_ = 0;
  }
  tail_->slots[tail_pos_++] = std::move(j);
  tail_->written.store(tail_pos_, std::memory_order_seq_cst);  // seq_cst: see wake_if_sleeping()
}

bool spsc_queue::has_jobs() const noexcept {
  auto* b = head_.get();
  if (b->read < b->written.load(std::memory_order_seq_cst)) return true;
  return b->read == block::size && b->next.load(std::memory_order_seq_cst);
}

std::size_t spsc_queue::drain() {
  std::size_t n = 0;
  for (;;) {
    auto* b = head_.get();
    auto w = b->written.load(std::memory_order_acquire);
    while (b->read < w) {
      auto j = std::move(b->slots[b->read]);
      b->slots[b->read++] = nullptr;
      ++n;
      try {
        j();
      } catch (...) {
        log::exception(std::current_exception());
      }
    }
    if (b->read < block::size || !b->next.load(std::memory_order_acquire)) return n;
    head_ = std::move(b->next_owner);  // the producer has moved on: free the spent block
  }
}

}  // namespace detail

event_loop::event_loop() {
  if (t_current) throw std::logic_error("one event_loop per thread");
  open_platform();
  t_current = this;
  root_.loop_ = this;  // the root is not registered: the loop handles it directly
  root_.on_error = log_unless_cancelled;
}

void event_loop::cancel_all() noexcept {
  root_.request_stop();
  for (auto* s : std::vector(sets_)) s->request_stop();  // a stop callback may create or end a scope
}

std::size_t event_loop::live_tasks() const noexcept {
  std::size_t n = root_.active();
  for (auto* s : sets_) n += s->active();
  return n;
}

event_loop::~event_loop() {
  try {
    // let every task (root and scopes) unwind through its cancellation, bounded
    cancel_all();
    auto deadline = clock::now() + std::chrono::seconds(5);
    while (live_tasks() > 0 && clock::now() < deadline) turn(std::chrono::milliseconds(10));
    if (live_tasks() > 0) log::warn("event loop closing with {} task(s) still running: destroying them", live_tasks());
  } catch (...) {
    log::exception(std::current_exception());
  }
  // while the loop still exists: their awaiters unregister from it
  for (auto* s : std::exchange(sets_, {})) {
    s->destroy_all();
    s->loop_ = nullptr;
  }
  root_.destroy_all();
  own_pool_.reset();  // workers may still post completions; abandoned waiters ignore them
  {
    std::lock_guard lock(posted_mtx_);
    posted_.clear();
  }
  ready_.clear();
  timers_.clear();
  active_timers_.clear();
  close_platform();
  t_current = nullptr;
}

event_loop* event_loop::try_current() noexcept { return t_current; }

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
  timers_.push_back(timer{when, id, std::move(fn)});
  std::ranges::push_heap(timers_, std::greater<>{});
  active_timers_.insert(id);
  return id;
}

void event_loop::cancel_timer(timer_id id) {
  if (active_timers_.erase(id) && timers_.size() > 2 * active_timers_.size() + 8) compact_timers();
}

void event_loop::compact_timers() {
  std::erase_if(timers_, [&](const timer& t) { return !active_timers_.contains(t.id); });
  std::ranges::make_heap(timers_, std::greater<>{});
}

std::chrono::milliseconds event_loop::next_timeout() const {
  if (!ready_.empty()) return std::chrono::milliseconds(0);
  if (timers_.empty()) return std::chrono::milliseconds(-1);  // infinite
  if (manual_) return std::chrono::milliseconds(0);  // manual time never passes by itself: poll, do not sleep
  auto d = std::chrono::ceil<std::chrono::milliseconds>(timers_.front().when - now());
  return std::max(d, std::chrono::milliseconds(0));
}

void event_loop::fire_timers() {
  auto t = now();
  while (!timers_.empty() && timers_.front().when <= t) {
    std::ranges::pop_heap(timers_, std::greater<>{});
    timer tm = std::move(timers_.back());
    timers_.pop_back();
    if (!active_timers_.erase(tm.id)) continue;  // cancelled
    tm.fn();
  }
}

clock::time_point now() noexcept { return t_current ? t_current->now() : clock::now(); }

void event_loop::run_once() { turn(next_timeout()); }

void event_loop::poll(std::chrono::milliseconds max_wait) {
  auto w = next_timeout();
  turn(w.count() < 0 ? max_wait : std::min(w, max_wait));
}

bool event_loop::inbox_pending() const noexcept {
  return std::ranges::any_of(inbox_, [](auto* q) { return q->has_jobs(); });
}

void event_loop::drain_inbox() {
  for (auto* q : inbox_) q->drain();
}

bool event_loop::busy() const {
  if (!ready_.empty() || (!timers_.empty() && timers_.front().when <= now()) || inbox_pending()) return true;
  std::lock_guard lock(posted_mtx_);
  return !posted_.empty();
}

void event_loop::advance(std::chrono::nanoseconds d) {
  if (!manual_) throw std::logic_error("event_loop::advance needs use_manual_time()");
  auto target = *manual_ + std::chrono::duration_cast<clock::duration>(d);
  for (;;) {
    while (busy()) turn(std::chrono::milliseconds(0));
    if (timers_.empty() || timers_.front().when > target) break;
    *manual_ = std::max(*manual_, timers_.front().when);  // step to the next due timer, in order
  }
  *manual_ = target;
  while (busy()) turn(std::chrono::milliseconds(0));
}

void event_loop::turn(std::chrono::milliseconds wait) {
  if (!inbox_.empty() && wait.count() != 0) {
    if (idle_poll_.count() > 0)
      for (auto until = clock::now() + idle_poll_; !inbox_pending() && clock::now() < until;) {
        std::this_thread::yield();  // not a pure spin: on a shared or oversubscribed CPU the peer must run
      }
    // announce the sleep, then look again: a producer either sees the flag or we see its job
    sleeping_.store(true, std::memory_order_seq_cst);
    if (inbox_pending()) wait = std::chrono::milliseconds(0);
  }
  if (wait.count() != 0 || ready_.empty() || resumed_ - polled_at_ >= io_poll_interval) {
    polled_at_ = resumed_;
    wait_platform(wait);
  }
  sleeping_.store(false, std::memory_order_relaxed);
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
  drain_inbox();
  fire_timers();
  // only what is ready now; anything scheduled while running waits for the next turn
#ifdef CBOT_CHAOS
  if (auto& rng = chaos_rng(); rng && ready_.size() > 1) std::shuffle(ready_.begin(), ready_.end(), *rng);
#endif
  for (auto n = ready_.size(); n > 0 && !ready_.empty(); --n) {
    auto h = ready_.front();
    ready_.pop_front();
    ++resumed_;
    h.resume();
  }
}

blocking_pool::blocking_pool(std::size_t threads)
    : size_(threads ? threads : std::max<std::size_t>(2, std::thread::hardware_concurrency())) {}

blocking_pool::~blocking_pool() {
  for (auto& t : threads_) t.request_stop();
  cv_.notify_all();
  threads_.clear();  // joins; each worker empties the queue before it leaves
}

void blocking_pool::submit(std::move_only_function<void()> job) {
  {
    std::lock_guard lock(m_);
    jobs_.push_back(std::move(job));
    if (threads_.empty())
      for (std::size_t i = 0; i < size_; ++i)
        threads_.emplace_back([this](std::stop_token st) {
          for (;;) {
            std::move_only_function<void()> next;
            {
              std::unique_lock wait_lock(m_);
              if (!cv_.wait(wait_lock, st, [&] { return !jobs_.empty(); })) return;
              next = std::move(jobs_.front());
              jobs_.pop_front();
            }
            next();
          }
        });
  }
  cv_.notify_one();
}

void event_loop::submit_blocking(std::move_only_function<void()> job) {
  if (!pool_) {
    own_pool_ = std::make_unique<blocking_pool>();
    pool_ = own_pool_.get();
  }
  pool_->submit(std::move(job));
}

void spawn(task<void> t) { event_loop::current().root().spawn(std::move(t)); }

task<void> sleep(std::chrono::milliseconds d) {
  if (d.count() <= 0)
    co_await yield();
  else
    co_await sleep_awaiter{d};
}

}  // namespace cbot
