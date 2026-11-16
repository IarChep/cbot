// Per-user rate limiting middleware.
export module cbot.bot.antiflood;
import std;
import cbot.net;
import cbot.bot.router;

export namespace cbot {

// Per-user token bucket: `burst` updates at once, refilled at `per_second`. Excess updates are
// dropped (after `on_drop`, if given). Updates without a user pass through. Use as middleware:
// b.use(antiflood(3.0, 5)); copies share their state.
class antiflood {
 public:
  antiflood(double per_second, int burst, std::move_only_function<net::task<void>(context&)> on_drop = {});
  net::task<void> operator()(context& c, next n);
  // Users with a bucket that is not full (the others are forgotten).
  std::size_t tracked_users() const noexcept;

 private:
  struct state;
  std::shared_ptr<state> st_;
};

}  // namespace cbot
