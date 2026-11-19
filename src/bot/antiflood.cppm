// Per-user rate limiting middleware.
export module cbot.bot.antiflood;
import std;
import cbot.core;
import cbot.bot.router;

export namespace cbot {

// Per-user token bucket: `burst` updates at once, refilled at `per_second`. Excess updates are
// dropped (after `on_drop`, if given). Updates without a user pass through. Use as middleware:
// b.use(antiflood(3.0, 5)); copies share their state. Under shards a user's bucket lives on
// shard_of(user id): one bucket per user for the whole bot, whichever chat (shard) they write in;
// a check from another shard is one on_shard round trip (private chats: chat = user, no hop).
class antiflood {
 public:
  antiflood(double per_second, int burst, std::copyable_function<task<void>(context&)> on_drop = {});
  task<void> operator()(context& c, next n);
  // Users with a bucket that is not full (the others are forgotten); all shards, for tests.
  std::size_t tracked_users() const noexcept;

 private:
  struct state;
  std::shared_ptr<state> st_;
};

}  // namespace cbot
