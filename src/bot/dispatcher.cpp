module cbot.bot.dispatcher;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.queue;

namespace cbot {

void dispatcher::push(tg::update u, std::string raw) {
  if (stopped_) return;
  auto key = update_queue::key_of(u);
  queue_.push(key, [this, u = std::move(u), raw = std::move(raw)]() mutable -> net::task<void> {
    context ctx(*s_, std::move(u), std::move(raw));
    co_await root_->dispatch(ctx);
  });
}

}  // namespace cbot
