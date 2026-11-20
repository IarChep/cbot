module cbot.bot.queue;
import std;
import cbot.log;
import cbot.core;
import cbot.tg.api;
import cbot.bot.update_info;

namespace cbot {

void update_queue::push(std::optional<std::int64_t> key, job j) {
  ++in_flight_;
  idle_.reset();
  if (!key) {
    tasks_.spawn(run(std::move(j)));
    return;
  }
  if (auto it = pending_.find(*key); it != pending_.end()) {
    it->second.push_back(std::move(j));  // chat busy: wait for its turn
    return;
  }
  pending_.emplace(*key, std::deque<job>{});
  tasks_.spawn(drain(*key, std::move(j)));
}

// One job. A stopped job (shutting down) is not a failure; a job that is stopped before it starts
// never runs. Either way it leaves the in-flight count.
task<void> update_queue::run(job j) {
  try {
    (void)co_await stopped_as_optional(j());
  } catch (...) {
    log::exception(std::current_exception());
  }
  if (--in_flight_ == 0) idle_.set();
}

// The chat's jobs in order. run() is shielded: when the queue stops, every waiting job still passes
// through run() (and is skipped there), so the count drains to zero.
task<void> update_queue::drain(std::int64_t key, job first) {
  co_await detail::shield(run(std::move(first)));
  for (;;) {
    auto it = pending_.find(key);
    if (it->second.empty()) {
      pending_.erase(it);
      co_return;
    }
    auto next = std::move(it->second.front());
    it->second.pop_front();
    co_await detail::shield(run(std::move(next)));
  }
}

task<bool> update_queue::idle(std::chrono::milliseconds timeout) {
  auto deadline = cbot::now() + timeout;
  while (in_flight_ > 0) {
    auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - cbot::now());
    if (left.count() <= 0 || !co_await idle_.wait(left)) co_return false;
  }
  co_return true;
}

std::optional<std::int64_t> update_queue::key_of(const tg::update& u) { return ordering_key(inspect(u)); }

}  // namespace cbot
