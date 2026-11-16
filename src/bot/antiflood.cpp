module cbot.bot.antiflood;
import std;
import cbot.net;
import cbot.bot.router;

namespace cbot {

struct antiflood::state {
  double rate;
  double burst;
  std::move_only_function<net::task<void>(context&)> on_drop;
  struct bucket {
    double tokens;
    net::clock::time_point last;
  };
  std::unordered_map<std::int64_t, bucket> users;
  net::clock::time_point last_sweep{};

  // A bucket idle for burst/rate seconds is full again: the same as no bucket.
  void sweep(net::clock::time_point now) {
    auto refill = std::chrono::duration<double>(burst / rate);
    if (now - last_sweep < refill) return;
    std::erase_if(users, [&](const auto& kv) { return now - kv.second.last >= refill; });
    last_sweep = now;
  }
};

antiflood::antiflood(double per_second, int burst, std::move_only_function<net::task<void>(context&)> on_drop)
    : st_(std::make_shared<state>(per_second, double(burst), std::move(on_drop))) {}

std::size_t antiflood::tracked_users() const noexcept { return st_->users.size(); }

net::task<void> antiflood::operator()(context& c, next n) {
  if (!c.has_user()) {
    co_await n();
    co_return;
  }
  auto now = net::clock::now();
  st_->sweep(now);
  auto [it, fresh] = st_->users.try_emplace(c.user().id, state::bucket{st_->burst, now});
  auto& b = it->second;
  b.tokens = std::min(st_->burst, b.tokens + std::chrono::duration<double>(now - b.last).count() * st_->rate);
  b.last = now;
  if (b.tokens >= 1.0) {
    b.tokens -= 1.0;
    co_await n();
  } else if (st_->on_drop) {
    co_await st_->on_drop(c);
  }
}

}  // namespace cbot
