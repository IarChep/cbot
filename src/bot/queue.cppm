export module cbot.bot.queue;
import std;
import cbot.core;
import cbot.tg.api;

export namespace cbot {

// Runs update handlers: one chat's updates strictly in order (so FSM steps never race), different
// chats in parallel. Keyless jobs run immediately.
class update_queue {
 public:
  using job = std::move_only_function<task<void>()>;

  void push(std::optional<std::int64_t> key, job j);

  // Jobs queued or running.
  inline std::size_t in_flight() const noexcept { return in_flight_; }
  // Waits until nothing is in flight; false if `timeout` passed first.
  task<bool> idle(std::chrono::milliseconds timeout);

  // Ordering key of an update: its chat, else the user (inline buttons), else none.
  static std::optional<std::int64_t> key_of(const tg::update& u);

  // The tasks running jobs (and whatever the owner spawns alongside): cancel and join them on
  // shutdown, before the services they use go away.
  inline scope& tasks() noexcept { return tasks_; }

 private:
  task<void> drain(std::int64_t key, job first);
  task<void> run(job j);

  std::unordered_map<std::int64_t, std::deque<job>> pending_;  // present = chat busy
  std::size_t in_flight_ = 0;
  event idle_;
  scope tasks_{scope::errors::log};
};

}  // namespace cbot
