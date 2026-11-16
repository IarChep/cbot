// Per-user rate limiting middleware.
export module cbot.bot.antiflood;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

export namespace cbot {

// Per-user token bucket: `burst` updates at once, refilled at `per_second`. Excess updates are
// dropped (after `on_drop`, if given). Updates without a user pass through.
middleware antiflood(double per_second, int burst, std::move_only_function<net::task<void>(context&)> on_drop = {});

}  // namespace cbot
