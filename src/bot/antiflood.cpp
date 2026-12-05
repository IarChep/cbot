module cbot.bot.antiflood;
import std;
import cbot.core;
import cbot.error;
import cbot.bot.router;
import cbot.bot.context;
import cbot.modules.inject;

namespace cbot {

// A bucket idle for burst/rate seconds is full again: the same as no bucket.
void flood_buckets::sweep(clock::time_point now, double rate, double burst) {
  auto refill = std::chrono::duration<double>(burst / rate);
  if (now - last_sweep_ < refill) return;
  std::erase_if(users_, [&](const auto& kv) { return now - kv.second.last >= refill; });
  last_sweep_ = now;
}

bool flood_buckets::take(std::int64_t user, double rate, double burst) {
  auto now = cbot::now();
  sweep(now, rate, burst);
  auto [it, fresh] = users_.try_emplace(user, bucket{burst, now});
  auto& b = it->second;
  b.tokens = std::min(burst, b.tokens + std::chrono::duration<double>(now - b.last).count() * rate);
  b.last = now;
  if (b.tokens < 1.0) return false;
  b.tokens -= 1.0;
  return true;
}

antiflood::antiflood(const config& c, flood_buckets&) : rate_(c.rate), burst_(double(c.burst)) {
  if (!(c.rate > 0) || c.burst < 1) throw config_error("modules.antiflood: rate must be > 0 and burst >= 1");
}

task<> antiflood::limit(context& c, next n) {
  if (!c.has_user()) {
    co_await n();
    co_return;
  }
  auto user = c.user().id;
  bool allowed = co_await on_shard(
      shard_of(user, shard_count()),
      [](std::int64_t u, double rate, double burst) { return cbot::service<flood_buckets>().take(u, rate, burst); }, user, rate_,
      burst_);
  if (allowed) co_await n();
}

}  // namespace cbot
