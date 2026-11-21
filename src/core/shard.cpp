module cbot.core.shard;
import std;
import cbot.log;

namespace cbot {

namespace {

thread_local shards* t_shards = nullptr;
thread_local std::size_t t_shard = 0;

// The calling thread is shard `i` of `s` while this lives (shard 0 is the caller of run()).
struct shard_binding {
  shards* prev_s = t_shards;
  std::size_t prev_i = t_shard;
  shard_binding(shards* s, std::size_t i) noexcept {
    t_shards = s;
    t_shard = i;
  }
  ~shard_binding() {
    t_shards = prev_s;
    t_shard = prev_i;
  }
  shard_binding(const shard_binding&) = delete;
  shard_binding& operator=(const shard_binding&) = delete;
};

}  // namespace

std::size_t shard_id() noexcept { return t_shard; }
std::size_t shard_count() noexcept { return t_shards ? t_shards->size() : 1; }
shards* shards::current() noexcept { return t_shards; }

shards::shards(shard_options o)
    : n_(o.threads ? o.threads : std::max(1u, std::thread::hardware_concurrency())),
      pin_(o.pin),
      idle_poll_(o.idle_poll),
      drain_timeout_(o.drain_timeout),
      pool_(o.blocking_threads),
      loops_(n_),
      finished_(n_) {
  q_.reserve(n_ * n_);
  for (std::size_t from = 0; from < n_; ++from)
    for (std::size_t to = 0; to < n_; ++to) q_.push_back(from == to ? nullptr : std::make_unique<detail::spsc_queue>());
}

shards::~shards() = default;

void shards::send(std::size_t to, std::move_only_function<void()> fn) {
  if (t_shards != this) throw std::logic_error("shards::send: the calling thread is not a shard of this runtime");
  if (to >= n_) throw std::out_of_range(std::format("shards::send: shard {} of {}", to, n_));
  if (to == t_shard) {
    event_loop::current().post(std::move(fn));
    return;
  }
  q_[t_shard * n_ + to]->push(std::move(fn));
  // loops_[to] stays valid here: loops are destroyed only after every shard stopped running jobs
  if (auto* l = loops_[to].load(std::memory_order_acquire)) l->wake_if_sleeping();
}

void shards::stop() noexcept {
  stop_requested_.store(true);
  std::lock_guard lock(loops_mtx_);
  for (auto& a : loops_)
    if (auto* l = a.load()) {
      try {
        l->post([l] { l->cancel_all(); });
      } catch (...) {  // allocation failure: nothing better to do in a noexcept stop
      }
    }
}

task<void> shards::runner(std::size_t i, body_fn& body, std::exception_ptr& err, event& finished) {
  try {
    if (!co_await stopped_as_optional(body(i))) err = std::make_exception_ptr(cancelled{});
  } catch (...) {
    err = std::current_exception();
  }
  // shard 0 counts finished bodies; the last one releases every shard
  send(0, [this] {
    if (++done_ < n_) return;
    for (std::size_t j = 0; j < n_; ++j) send(j, [this, j] { finished_[j]->set(); });
  });
  co_await finished.wait();
}

void shards::shard_main(std::size_t i, body_fn& body, std::exception_ptr& err, std::latch& ready,
                        std::barrier<>& sync) {
  shard_binding bind(this, i);
  if (pin_) detail::pin_current_thread(i);
  std::optional<event_loop> loop;
  event finished;
  try {
    loop.emplace();
    loop->use_pool(&pool_);
    loop->set_idle_poll(idle_poll_);
    std::vector<detail::spsc_queue*> in;
    for (std::size_t from = 0; from < n_; ++from)
      if (from != i) in.push_back(q_[from * n_ + i].get());
    loop->set_inbox(std::move(in));
    finished_[i] = &finished;
    std::lock_guard lock(loops_mtx_);
    loops_[i].store(&*loop, std::memory_order_release);
  } catch (...) {
    err = std::current_exception();
    failed_.store(true);
  }
  ready.arrive_and_wait();  // every loop exists (or one failed) before anyone sends

  if (loop && !failed_.load()) {
    if (stop_requested_.load()) loop->cancel_all();
    try {
      loop->run(runner(i, body, err, finished));
    } catch (...) {
      if (!err) err = std::current_exception();
    }
    // Cancel what is left on this shard while every shard keeps serving its inbox. Tasks that do
    // not end in time are destroyed here too, not later in ~event_loop: what their frames send
    // home on the way out (a foreign<P> handle's object) must still be served (Seastar likewise
    // waits for the background destruction of foreign_ptr).
    try {
      loop->cancel_all();
      auto deadline = std::chrono::steady_clock::now() + drain_timeout_;
      while (loop->live_tasks() > 0 && std::chrono::steady_clock::now() < deadline)
        loop->poll(std::chrono::milliseconds(10));
      if (loop->live_tasks() > 0) {
        log::warn("shard {}: {} task(s) did not stop in {}: destroying them", i, loop->live_tasks(), drain_timeout_);
        loop->destroy_tasks();
      }
      drained_.fetch_add(1);
      while (drained_.load() < n_) loop->poll(std::chrono::milliseconds(1));
      loop->poll(std::chrono::milliseconds(0));  // what a shard sent just before the last fetch_add
    } catch (...) {
      log::exception(std::current_exception());
      drained_.fetch_add(1);
    }
  } else {
    drained_.fetch_add(1);
  }

  sync.arrive_and_wait();  // no shard runs tasks or jobs any more: no sends, no wake-ups
  {
    std::lock_guard lock(loops_mtx_);
    loops_[i].store(nullptr);
  }
  finished_[i] = nullptr;
  sync.arrive_and_wait();  // every loop pointer is gone before any loop is destroyed
}

void shards::run_all(body_fn body) {
  if (t_shards) throw std::logic_error("shards::run: already on a shard");
  if (event_loop::try_current()) throw std::logic_error("shards::run: the calling thread already has an event_loop");
  stop_requested_.store(false);
  failed_.store(false);
  drained_.store(0);
  done_ = 0;
  std::vector<std::exception_ptr> errs(n_);
  std::latch ready{std::ptrdiff_t(n_)};
  std::barrier<> sync{std::ptrdiff_t(n_)};
  {
    // ponytail: if creating thread k fails, threads 1..k-1 wait on `ready` forever; add a
    // start-up abort path if thread creation failures matter.
    std::vector<std::jthread> threads;
    threads.reserve(n_ - 1);
    for (std::size_t i = 1; i < n_; ++i)
      threads.emplace_back([&, i] { shard_main(i, body, errs[i], ready, sync); });
    shard_main(0, body, errs[0], ready, sync);
  }  // joins
  bool stopped = stop_requested_.load();
  for (auto& e : errs)
    if (e && !(stopped && is_cancelled(e))) std::rethrow_exception(e);
}

}  // namespace cbot
