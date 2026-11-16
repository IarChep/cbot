module cbot.bot.jobs;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

namespace cbot {

namespace {

using job_state = std::shared_ptr<jobs_t::state>;

net::task<void> run_safely(jobs_t::state& s) {
  try {
    co_await s.fn();
  } catch (...) {
    log::exception(std::current_exception());
  }
}

net::task<void> once_runner(job_state s, std::chrono::milliseconds delay) {
  co_await net::sleep(delay);
  if (!s->cancelled) co_await run_safely(*s);
  s->done = true;
}

net::task<void> repeating_runner(job_state s, std::chrono::milliseconds interval, std::chrono::milliseconds first) {
  co_await net::sleep(first);
  while (!s->cancelled) {
    co_await run_safely(*s);
    co_await net::sleep(interval);
  }
  s->done = true;
}

net::task<void> daily_runner(job_state s, std::chrono::seconds tod) {
  while (!s->cancelled) {
    auto now = std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::system_clock::now());
    co_await net::sleep(std::chrono::duration_cast<std::chrono::milliseconds>(next_daily(now, tod) - now));
    if (!s->cancelled) co_await run_safely(*s);
  }
  s->done = true;
}

}  // namespace

std::chrono::sys_seconds next_daily(std::chrono::sys_seconds now, std::chrono::seconds time_of_day) {
  auto today = std::chrono::floor<std::chrono::days>(now);
  auto at = today + time_of_day;
  return at > now ? at : at + std::chrono::days(1);
}

jobs_t::id jobs_t::add(std::shared_ptr<state> s) {
  std::erase_if(jobs_, [](const auto& kv) { return kv.second->done; });
  auto i = next_id_++;
  jobs_.emplace(i, std::move(s));
  return i;
}

jobs_t::id jobs_t::run_once(std::chrono::milliseconds delay, job j) {
  auto s = std::make_shared<state>(std::move(j));
  net::spawn(once_runner(s, delay));
  return add(std::move(s));
}

jobs_t::id jobs_t::run_repeating(std::chrono::milliseconds interval, job j, std::optional<std::chrono::milliseconds> first) {
  auto s = std::make_shared<state>(std::move(j));
  net::spawn(repeating_runner(s, interval, first.value_or(interval)));
  return add(std::move(s));
}

jobs_t::id jobs_t::run_daily(std::chrono::seconds utc_time_of_day, job j) {
  auto s = std::make_shared<state>(std::move(j));
  net::spawn(daily_runner(s, utc_time_of_day));
  return add(std::move(s));
}

bool jobs_t::cancel(id job_id) {
  auto it = jobs_.find(job_id);
  if (it == jobs_.end() || it->second->done) return false;
  it->second->cancelled = true;
  jobs_.erase(it);
  return true;
}

}  // namespace cbot
