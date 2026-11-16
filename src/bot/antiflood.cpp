module cbot.bot.antiflood;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

namespace cbot {

namespace {
struct flood_state {
  double rate;
  double burst;
  std::move_only_function<net::task<void>(context&)> on_drop;
  struct bucket {
    double tokens;
    net::clock::time_point last;
  };
  std::unordered_map<std::int64_t, bucket> users;
};
}  // namespace

middleware antiflood(double per_second, int burst, std::move_only_function<net::task<void>(context&)> on_drop) {
  auto st = std::make_shared<flood_state>(per_second, double(burst), std::move(on_drop));
  return [st](context& c, next n) -> net::task<void> {
    auto* u = c.user();
    if (!u) {
      co_await n();
      co_return;
    }
    auto now = net::clock::now();
    auto [it, fresh] = st->users.try_emplace(u->id, flood_state::bucket{st->burst, now});
    auto& b = it->second;
    b.tokens = std::min(st->burst, b.tokens + std::chrono::duration<double>(now - b.last).count() * st->rate);
    b.last = now;
    if (b.tokens >= 1.0) {
      b.tokens -= 1.0;
      co_await n();
    } else if (st->on_drop) {
      co_await st->on_drop(c);
    }
  };
}

}  // namespace cbot
