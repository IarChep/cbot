module cbot.bot.queue;
import std;
import cbot.log;
import cbot.net;
import cbot.tg.api;

namespace cbot::bot {

void update_queue::push(std::optional<std::int64_t> key, job j) {
  ++in_flight_;
  idle_.reset();
  if (!key) {
    net::spawn(run(std::move(j)));
    return;
  }
  if (auto it = pending_.find(*key); it != pending_.end()) {
    it->second.push_back(std::move(j));  // chat busy: wait for its turn
    return;
  }
  pending_.emplace(*key, std::deque<job>{});
  net::spawn(drain(*key, std::move(j)));
}

net::task<void> update_queue::run(job j) {
  try {
    co_await j();
  } catch (...) {
    log::exception(std::current_exception());
  }
  if (--in_flight_ == 0) idle_.set();
}

net::task<void> update_queue::drain(std::int64_t key, job first) {
  co_await run(std::move(first));
  for (;;) {
    auto it = pending_.find(key);
    if (it->second.empty()) {
      pending_.erase(it);
      co_return;
    }
    auto next = std::move(it->second.front());
    it->second.pop_front();
    co_await run(std::move(next));
  }
}

net::task<bool> update_queue::idle(std::chrono::milliseconds timeout) {
  auto deadline = net::clock::now() + timeout;
  while (in_flight_ > 0) {
    auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - net::clock::now());
    if (left.count() <= 0 || !co_await idle_.wait(left)) co_return false;
  }
  co_return true;
}

std::optional<std::int64_t> update_queue::key_of(const tg::update& u) {
  for (auto* m : {&u.message, &u.edited_message, &u.channel_post, &u.edited_channel_post})
    if (*m) return (*m)->chat.id;
  if (u.callback_query) {
    if (u.callback_query->message) return u.callback_query->message->chat.id;
    return u.callback_query->from.id;
  }
  return std::nullopt;
}

}  // namespace cbot::bot
