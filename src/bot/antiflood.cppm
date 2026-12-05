// Per-user rate limiting (phase 5 spec B.2): a built-in module, added as a root —
//   cbot::bot<^^demo, ^^cbot::antiflood> b(cfg);      // config: "modules": {"antiflood": {"rate": 3, "burst": 5}}
// A token bucket per user: `burst` updates at once, refilled at `rate` per second; excess updates are
// dropped (the handler does not run). Updates without a user pass through. One bucket per user for
// the whole bot: it lives on shard_of(user id), in that shard's flood_buckets service, whichever chat
// (shard) the user writes in; a check from another shard is one on_shard round trip (a private chat
// is on the user's shard: no hop).
export module cbot.bot.antiflood;
import std;
import cbot.core;
import cbot.error;
import cbot.bot.router;
import cbot.bot.context;
import cbot.modules.inject;

export namespace cbot {

// The buckets of the users that live on one shard (a service per shard: one thread touches it).
struct [[=cbot::service("antiflood_buckets")]] flood_buckets {
  // Takes a token of `user` if there is one.
  bool take(std::int64_t user, double rate, double burst);
  // Users with a bucket that is not full (the others are forgotten), on this shard.
  inline std::size_t tracked() const noexcept { return users_.size(); }

 private:
  struct bucket {
    double tokens;
    clock::time_point last;
  };
  void sweep(clock::time_point now, double rate, double burst);
  std::unordered_map<std::int64_t, bucket> users_;
  clock::time_point last_sweep_{};
};

struct [[=cbot::module("antiflood")]] antiflood {
  struct config {
    double rate = 3.0;  // tokens per second
    int burst = 5;      // updates at once
  };
  antiflood(const config& c, flood_buckets& b);
  [[=cbot::on::middleware(cbot::everywhere)]] task<> limit(context& c, next n);

 private:
  double rate_, burst_;
};

}  // namespace cbot
