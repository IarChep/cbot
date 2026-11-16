export module cbot.bot.dispatcher;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.queue;

export namespace cbot {

// Turns incoming updates into handler runs: one chat's updates in order, chats in parallel.
// A handler runs in a session; one waiting in ask() is parked under its (chat, user) and gets that
// pair's next update (after the root middleware) instead of the router.
class dispatcher {
 public:
  dispatcher(router& root, services& s) : root_(&root), s_(&s) {}
  ~dispatcher();

  void push(tg::update u, std::string raw);
  // Updates queued or being handled; parked dialogs do not count.
  std::size_t in_flight() const noexcept { return queue_.in_flight(); }
  // Waits until nothing is in flight; false if `timeout` passed first.
  net::task<bool> idle(std::chrono::milliseconds timeout) { return queue_.idle(timeout); }
  // Stops taking updates and cancels parked dialogs (dialog_cancelled{shutdown}).
  void shutdown();

 private:
  struct session;
  using key = std::pair<std::int64_t, std::int64_t>;  // (chat, user)
  net::task<void> handle(tg::update u, std::string raw);
  net::task<void> start(tg::update u, std::string raw);
  net::task<void> answer(std::shared_ptr<session> s, context& c, tg::update u, std::string raw);
  net::task<void> cancel(std::shared_ptr<session> s, dialog_cancelled::why why);

  router* root_;
  services* s_;
  update_queue queue_;
  std::map<key, std::shared_ptr<session>> waiters_;
  bool stopped_ = false;
};

}  // namespace cbot
