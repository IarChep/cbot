module cbot.bot.jobs;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.error;
import cbot.storage.database;

namespace cbot {

namespace {

// What a persistent job looks like in KV.
struct job_record {
  std::string type;          // qualified name of the payload struct
  json::raw_json payload;
  std::int64_t run_at = 0;   // unix seconds
};

std::string random_id() {
  static constexpr std::string_view hex = "0123456789abcdef";
  thread_local std::mt19937_64 rng{std::random_device{}()};
  std::string id(16, '0');
  for (auto& ch : id) ch = hex[rng() % 16];
  return id;
}

std::int64_t unix_now() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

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

// ---- persistent jobs ----

net::task<std::string> jobs_t::schedule(std::string type, std::string payload, std::int64_t run_at) {
  auto job_id = random_id();
  job_record r{std::move(type), json::raw_json{std::move(payload)}, run_at};
  co_await db_->set("job:" + job_id, r);
  arm(job_id, run_at);
  co_return job_id;
}

net::task<bool> jobs_t::cancel(std::string job_id) {
  if (!db_) co_return false;
  co_return co_await db_->remove("job:" + job_id);  // fire() finds no record and does nothing
}

net::task<void> jobs_t::load(storage::database& db) {
  db_ = &db;
  auto all = co_await db.scan<job_record>("job:");
  for (auto& [key, r] : all) {
    if (!typed_.contains(r.type)) log::warn("job {}: no handler for {} (jobs.on<T>), kept for later", key, r.type);
    arm(key.substr(4), r.run_at);
  }
}

void jobs_t::arm(std::string job_id, std::int64_t run_at) {
  net::spawn(fire(std::move(job_id), run_at));
}

net::task<void> jobs_t::fire(std::string job_id, std::int64_t run_at) {
  auto wait = std::chrono::seconds(run_at - unix_now());
  if (wait.count() > 0) co_await net::sleep(wait);
  auto key = "job:" + job_id;
  try {
    auto r = co_await db_->get<job_record>(key);
    if (!r) co_return;  // cancelled
    auto h = typed_.find(r->type);
    if (h == typed_.end()) co_return;  // no handler: stays stored (warned at start)
    try {
      co_await h->second(owner_, std::move(r->payload.text));
    } catch (...) {
      log::exception(std::current_exception());  // no retries: the record goes
    }
    co_await db_->remove(key);
  } catch (...) {
    log::exception(std::current_exception());
  }
}

}  // namespace cbot
