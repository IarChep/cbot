module cbot.bot.jobs;
import std;
import cbot.json;
import cbot.log;
import cbot.core;
import cbot.error;
import cbot.storage.collection;

namespace cbot {

namespace {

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

task<void> run_safely(jobs_t::state& s) {
  try {
    co_await s.fn();
  } catch (...) {
    log::exception(std::current_exception());
  }
}

task<void> once_runner(job_state s, std::chrono::milliseconds delay) {
  co_await sleep(delay);
  if (!s->cancelled) co_await run_safely(*s);
  s->done = true;
}

task<void> repeating_runner(job_state s, std::chrono::milliseconds interval, std::chrono::milliseconds first) {
  co_await sleep(first);
  while (!s->cancelled) {
    co_await run_safely(*s);
    co_await sleep(interval);
  }
  s->done = true;
}

task<void> daily_runner(job_state s, std::chrono::seconds tod) {
  while (!s->cancelled) {
    auto now = std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::system_clock::now());
    co_await sleep(std::chrono::duration_cast<std::chrono::milliseconds>(next_daily(now, tod) - now));
    if (!s->cancelled) co_await run_safely(*s);
  }
  s->done = true;
}

}  // namespace

async_generator<std::size_t> daily(std::chrono::seconds utc_time_of_day) {
  for (std::size_t n = 1;; ++n) {
    auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    co_await sleep(std::chrono::duration_cast<std::chrono::milliseconds>(next_daily(now, utc_time_of_day) - now));
    co_yield n;
  }
}

std::chrono::sys_seconds next_daily(std::chrono::sys_seconds now, std::chrono::seconds time_of_day) {
  auto today = std::chrono::floor<std::chrono::days>(now);
  auto at = today + time_of_day;
  return at > now ? at : at + std::chrono::days(1);
}

namespace {
thread_local jobs_t* t_jobs = nullptr;
}  // namespace

jobs_t::~jobs_t() {
  if (t_jobs == this) t_jobs = nullptr;
}

jobs_t* jobs_t::current() noexcept { return t_jobs; }

void jobs_t::attach(job_store& store) {
  store_ = &store;
  runtime_ = shards::current();
  home_ = shard_id();
  t_jobs = this;
}

jobs_t* jobs_t::elsewhere() const noexcept {
  if (!runtime_ || shards::current() != runtime_ || shard_id() == home_) return nullptr;
  return t_jobs != this ? t_jobs : nullptr;
}

task<void> jobs_t::close() {
  tasks_.request_stop();
  co_await tasks_.join();
}

jobs_t::id jobs_t::add(std::shared_ptr<state> s) {
  std::erase_if(jobs_, [](const auto& kv) { return kv.second->done; });
  auto i = next_id_++;
  jobs_.emplace(i, std::move(s));
  return i;
}

jobs_t::id jobs_t::run_once(std::chrono::milliseconds delay, job j) {
  if (auto* here = elsewhere()) return here->run_once(delay, std::move(j));
  auto s = std::make_shared<state>(std::move(j));
  tasks_.spawn(once_runner(s, delay));
  return add(std::move(s));
}

jobs_t::id jobs_t::run_repeating(std::chrono::milliseconds interval, job j, std::optional<std::chrono::milliseconds> first) {
  if (auto* here = elsewhere()) return here->run_repeating(interval, std::move(j), first);
  auto s = std::make_shared<state>(std::move(j));
  tasks_.spawn(repeating_runner(s, interval, first.value_or(interval)));
  return add(std::move(s));
}

jobs_t::id jobs_t::run_daily(std::chrono::seconds utc_time_of_day, job j) {
  if (auto* here = elsewhere()) return here->run_daily(utc_time_of_day, std::move(j));
  auto s = std::make_shared<state>(std::move(j));
  tasks_.spawn(daily_runner(s, utc_time_of_day));
  return add(std::move(s));
}

bool jobs_t::cancel(id job_id) {
  if (auto* here = elsewhere()) return here->cancel(job_id);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end() || it->second->done) return false;
  it->second->cancelled = true;
  jobs_.erase(it);
  return true;
}

// ---- persistent jobs ----

task<std::string> jobs_t::schedule(std::string type, std::string payload, std::int64_t run_at) {
  if (auto* here = elsewhere()) co_return co_await here->schedule(std::move(type), std::move(payload), run_at);
  auto job_id = random_id();
  job_record r{type, json::raw_json{payload}, run_at};
  (void)co_await store_->put(job_id, r);
  arm_for(type, payload, job_id, run_at, shard_id());
  co_return job_id;
}

void jobs_t::arm_for(const std::string& type, const std::string& payload, std::string job_id, std::int64_t run_at,
                     std::size_t fallback) {
  auto* s = shards::current();
  std::size_t target = fallback;
  if (s && s->size() > 1)
    if (auto* k = key_of(type))
      if (auto key = (*k)(payload)) target = shard_of(*key, s->size());
  if (!s || target == shard_id()) {
    arm(std::move(job_id), run_at);
    return;
  }
  s->send(target, [job_id = std::move(job_id), run_at]() mutable {
    if (auto* j = jobs_t::current()) j->arm(std::move(job_id), run_at);
  });
}

task<bool> jobs_t::cancel(std::string job_id) {
  if (auto* here = elsewhere()) co_return co_await here->cancel(std::move(job_id));
  if (!store_) co_return false;
  co_return co_await store_->remove(job_id);  // fire() finds no record and does nothing
}

task<void> jobs_t::resume_stored() {
  if (!store_) throw cbot::error("jobs: attach() storage before resume_stored()");
  auto all = co_await store_->scan("");
  for (auto& [job_id, r] : all) {
    if (!handles(r.type)) log::warn("job {}: no handler for {} (on::job), kept for later", job_id, r.type);
    arm_for(r.type, r.payload.text, job_id, r.run_at, shard_id());
  }
}

void jobs_t::arm(std::string job_id, std::int64_t run_at) {
  tasks_.spawn(fire(std::move(job_id), run_at));
}

task<void> jobs_t::fire(std::string job_id, std::int64_t run_at) {
  auto wait = std::chrono::seconds(run_at - unix_now());
  if (wait.count() > 0) co_await sleep(wait);
  try {
    auto r = co_await store_->get(job_id);
    if (!r) co_return;  // cancelled
    auto* h = handler_of(r->type);
    if (!h) co_return;  // no handler: stays stored (warned at start)
    try {
      co_await (*h)(owner_, std::move(r->payload.text));
    } catch (...) {
      log::exception(std::current_exception());  // no retries: the record goes
    }
    (void)co_await store_->remove(job_id);
  } catch (...) {
    log::exception(std::current_exception());
  }
}

}  // namespace cbot
