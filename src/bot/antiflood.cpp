module cbot.bot.antiflood;
import std;
import cbot.core;
import cbot.bot.router;

namespace cbot {

struct antiflood::state {
  struct bucket {
    double tokens;
    clock::time_point last;
  };
  // The buckets of the users that live on one shard: touched only by that shard's thread.
  struct alignas(64) part {
    std::unordered_map<std::int64_t, bucket> users;
    clock::time_point last_sweep{};
    std::optional<std::copyable_function<task<void>(context&)>> on_drop;  // this shard's copy
  };

  double rate;
  double burst;
  std::copyable_function<task<void>(context&)> on_drop;  // copied once into each shard's part
  // ponytail: one part per possible shard (config allows 1..256 threads); index by shard_id()
  std::vector<part> parts = std::vector<part>(256);

  // A bucket idle for burst/rate seconds is full again: the same as no bucket.
  void sweep(part& p, clock::time_point now) {
    auto refill = std::chrono::duration<double>(burst / rate);
    if (now - p.last_sweep < refill) return;
    std::erase_if(p.users, [&](const auto& kv) { return now - kv.second.last >= refill; });
    p.last_sweep = now;
  }

  // On the user's shard: takes a token if there is one.
  bool take(std::int64_t user) {
    auto& p = parts.at(shard_id());
    auto now = cbot::now();
    sweep(p, now);
    auto [it, fresh] = p.users.try_emplace(user, bucket{burst, now});
    auto& b = it->second;
    b.tokens = std::min(burst, b.tokens + std::chrono::duration<double>(now - b.last).count() * rate);
    b.last = now;
    if (b.tokens < 1.0) return false;
    b.tokens -= 1.0;
    return true;
  }
};

antiflood::antiflood(double per_second, int burst, std::copyable_function<task<void>(context&)> on_drop)
    : st_(std::make_shared<state>(per_second, double(burst), std::move(on_drop))) {}

std::size_t antiflood::tracked_users() const noexcept {
  std::size_t n = 0;
  for (auto& p : st_->parts) n += p.users.size();
  return n;
}

task<void> antiflood::operator()(context& c, next n) {
  if (!c.has_user()) {
    co_await n();
    co_return;
  }
  auto user = c.user().id;
  auto home = shard_of(user, shard_count());
  bool allowed;
  if (home == shard_id()) {
    allowed = st_->take(user);
  } else {
    // the state outlives every shard's router copy, so its address may cross (on_shard rejects
    // pointers); the remote side touches only its own part
    allowed = co_await on_shard(
        home, [](std::uintptr_t st, std::int64_t u) { return reinterpret_cast<state*>(st)->take(u); },
        reinterpret_cast<std::uintptr_t>(st_.get()), user);
  }
  if (allowed) {
    co_await n();
  } else if (st_->on_drop) {
    auto& part = st_->parts.at(shard_id());
    if (!part.on_drop) part.on_drop = st_->on_drop;
    co_await (*part.on_drop)(c);
  }
}

}  // namespace cbot
