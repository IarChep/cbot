// Shards: N threads with one event_loop each; a chat is pinned to one shard, so shard state is
// touched by one thread only (spec phase 4, part B).
export module cbot.core.shard;
import std;
export import cbot.core.sync;

export namespace cbot {

// splitmix64 finaliser: consecutive ids (chat ids are) spread evenly over shards.
constexpr std::uint64_t mix(std::uint64_t x) noexcept {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}
constexpr std::size_t shard_of(std::int64_t key, std::size_t n) noexcept {
  return std::size_t(mix(std::uint64_t(key)) % n);
}

// The calling thread's shard: 0 and 1 outside shards::run().
std::size_t shard_id() noexcept;
std::size_t shard_count() noexcept;

struct shard_options {
  std::size_t threads = 0;  // 0: std::thread::hardware_concurrency()
  bool pin = false;         // pin shard i to CPU i
};

class shards {
 public:
  explicit shards(shard_options o = {});
  ~shards();
  shards(const shards&) = delete;
  shards& operator=(const shards&) = delete;

  std::size_t size() const noexcept { return n_; }

  // Runs f(i) on every shard i, each on its own thread with its own event_loop; shard 0 is the
  // calling thread (which must not have a loop yet). Returns once every f(i) has finished and every
  // shard has cancelled and drained its remaining tasks: shard 0's result, or the first failure in
  // shard order. After stop(), a value run throws cancelled.
  template <class T>
  T run(std::function<task<T>(std::size_t)> f);

  // Any thread: cancel every shard's tasks; run() then returns.
  void stop() noexcept;

  // A shard thread of this runtime: run `fn` on shard `to`'s loop thread. FIFO per (from, to).
  void send(std::size_t to, std::move_only_function<void()> fn);

  // The runtime the calling thread is a shard of, or nullptr.
  static shards* current() noexcept;

 private:
  using body_fn = std::function<task<void>(std::size_t)>;
  void run_all(body_fn body);
  void shard_main(std::size_t i, body_fn& body, std::exception_ptr& err, std::latch& ready, std::barrier<>& sync);
  task<void> runner(std::size_t i, body_fn& body, std::exception_ptr& err, event& finished);

  std::size_t n_;
  bool pin_;
  std::vector<std::unique_ptr<detail::spsc_queue>> q_;  // q_[from * n_ + to]; none for from == to
  std::vector<std::atomic<event_loop*>> loops_;          // set while shard i's loop may take wake-ups
  std::vector<event*> finished_;                         // shard i's "everyone is done" event
  std::mutex loops_mtx_;                                 // stop() against loop teardown
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> failed_{false};                      // a shard could not start its loop
  std::atomic<std::size_t> drained_{0};
  std::size_t done_ = 0;                                 // shard 0's thread only
};

}  // namespace cbot

namespace cbot::detail {

template <class T>
task<void> store_result(task<T> t, std::optional<T>& out) {
  out.emplace(co_await std::move(t));
}

template <class T>
task<void> discard_result(task<T> t) {
  co_await std::move(t);
}

}  // namespace cbot::detail

export namespace cbot {

template <class T>
T shards::run(std::function<task<T>(std::size_t)> f) {
  if constexpr (std::is_void_v<T>) {
    run_all([&](std::size_t i) { return detail::discard_result(f(i)); });
  } else {
    std::optional<T> out;
    run_all([&](std::size_t i) { return i == 0 ? detail::store_result(f(0), out) : detail::discard_result(f(i)); });
    if (!out) throw cancelled{};  // stopped before shard 0 produced its result
    return std::move(*out);
  }
}

}  // namespace cbot
