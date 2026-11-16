export module cbot.bot.queue;
import std;
import cbot.net;
import cbot.tg.api;

export namespace cbot::bot {

// Runs update handlers: one chat's updates strictly in order (so FSM steps never race), different
// chats in parallel. Keyless jobs run immediately.
class update_queue {
 public:
  using job = std::move_only_function<net::task<void>()>;

  void push(std::optional<std::int64_t> key, job j);

  // Jobs queued or running.
  std::size_t in_flight() const noexcept { return in_flight_; }
  // Waits until nothing is in flight; false if `timeout` passed first.
  net::task<bool> idle(std::chrono::milliseconds timeout);

  // Ordering key of an update: its chat, else the user (inline buttons), else none.
  static std::optional<std::int64_t> key_of(const tg::update& u);

 private:
  net::task<void> drain(std::int64_t key, job first);
  net::task<void> run(job j);

  std::unordered_map<std::int64_t, std::deque<job>> pending_;  // present = chat busy
  std::size_t in_flight_ = 0;
  net::event idle_;
};

}  // namespace cbot::bot
