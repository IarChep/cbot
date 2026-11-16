export module cbot.bot.dispatcher;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.queue;

export namespace cbot {

// Turns incoming updates into handler runs: a context per update, one chat's updates in order,
// chats in parallel.
class dispatcher {
 public:
  dispatcher(router& root, services& s) : root_(&root), s_(&s) {}

  void push(tg::update u, std::string raw);
  std::size_t in_flight() const noexcept { return queue_.in_flight(); }
  // Waits until nothing is in flight; false if `timeout` passed first.
  net::task<bool> idle(std::chrono::milliseconds timeout) { return queue_.idle(timeout); }
  // Stops taking updates.
  void shutdown() { stopped_ = true; }

 private:
  router* root_;
  services* s_;
  update_queue queue_;
  bool stopped_ = false;
};

}  // namespace cbot
