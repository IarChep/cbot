export module cbot.bot.dispatcher;
import std;
import cbot.core;
import cbot.tg.api;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.queue;

export namespace cbot {

// Turns incoming updates into handler runs: one chat's updates in order, chats in parallel.
// A handler runs in a session; one waiting in ask() is parked under its (chat, user) and gets that
// pair's next update (after the root middleware) instead of the router; another registered command
// or a press that ask() does not take ends it and runs as a new update.
class dispatcher {
 public:
  dispatcher(detail::router& root, services& s);
  ~dispatcher();
  dispatcher(const dispatcher&) = delete;
  dispatcher& operator=(const dispatcher&) = delete;

  // The calling thread's (shard's) dispatcher: the one constructed last on it, nullptr if none.
  static dispatcher* current() noexcept;

  void push(tg::update u, std::string raw);
  // Updates queued or being handled; parked dialogs do not count.
  inline std::size_t in_flight() const noexcept { return queue_.in_flight(); }
  // Waits until nothing is in flight; false if `timeout` passed first.
  inline task<bool> idle(std::chrono::milliseconds timeout) { return queue_.idle(timeout); }
  // Stops taking updates and cancels parked dialogs (dialog_cancelled{shutdown}).
  void shutdown();
  // shutdown(), then waits up to `grace` for running handlers, then cancels the rest (their waits
  // throw cancelled) and waits until every handler task has ended. Call before the services go.
  task<void> close(std::chrono::milliseconds grace);

  // At start, on shard 0 once every shard has its dispatcher: every dialog mark the previous run
  // left (storage spec 7.4) goes to the shard of its chat, whose router runs on_dialog_interrupted
  // in that chat's queue; the mark is deleted after the hooks, whatever they did.
  task<void> report_interrupted_dialogs();
  void report_interrupted(interrupted_dialog d);  // on this shard

 private:
  struct session;
  using key = std::pair<std::int64_t, std::int64_t>;  // (chat, user)
  task<void> handle(tg::update u, std::string raw);
  task<void> start(tg::update u, std::string raw);
  task<void> run_session(std::shared_ptr<session> s);
  task<void> answer(std::shared_ptr<session> s, context& c, tg::update u, std::string raw);
  task<void> cancel(std::shared_ptr<session> s, dialog_cancelled::why why);
  task<void> interrupted(interrupted_dialog d);
  task<void> forget_dialog(key k);

  detail::router* root_;
  services* s_;
  update_queue queue_;
  std::map<key, std::shared_ptr<session>> waiters_;
  bool stopped_ = false;
};

// Hands an update to the dispatcher of its shard: shard_of(chat, else user) under shards, round
// robin without a key; the calling thread's dispatcher without shards. Updates of one chat keep
// their order (one queue per shard pair).
void route_update(tg::update u, std::string raw);

}  // namespace cbot
