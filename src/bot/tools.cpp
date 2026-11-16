module cbot.bot.tools;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

namespace cbot::bot {

// ---------------------------------------------------------------- jobs

namespace {

using job_state = std::shared_ptr<jobs::state>;

net::task<void> run_safely(jobs::state& s) {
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

jobs::id jobs::add(std::shared_ptr<state> s) {
  std::erase_if(jobs_, [](const auto& kv) { return kv.second->done; });
  auto i = next_id_++;
  jobs_.emplace(i, std::move(s));
  return i;
}

jobs::id jobs::run_once(std::chrono::milliseconds delay, job j) {
  auto s = std::make_shared<state>(std::move(j));
  net::spawn(once_runner(s, delay));
  return add(std::move(s));
}

jobs::id jobs::run_repeating(std::chrono::milliseconds interval, job j, std::optional<std::chrono::milliseconds> first) {
  auto s = std::make_shared<state>(std::move(j));
  net::spawn(repeating_runner(s, interval, first.value_or(interval)));
  return add(std::move(s));
}

jobs::id jobs::run_daily(std::chrono::seconds utc_time_of_day, job j) {
  auto s = std::make_shared<state>(std::move(j));
  net::spawn(daily_runner(s, utc_time_of_day));
  return add(std::move(s));
}

bool jobs::cancel(id job_id) {
  auto it = jobs_.find(job_id);
  if (it == jobs_.end() || it->second->done) return false;
  it->second->cancelled = true;
  jobs_.erase(it);
  return true;
}

// ---------------------------------------------------------------- filters

predicate F::text() {
  return predicate([](const context& c) { return !c.text().empty(); });
}
predicate F::text_is(std::string s) {
  return predicate([s = std::move(s)](const context& c) { return c.text() == s; });
}
predicate F::text_starts_with(std::string prefix) {
  return predicate([p = std::move(prefix)](const context& c) { return c.text().starts_with(p); });
}
predicate F::text_contains(std::string part) {
  return predicate([p = std::move(part)](const context& c) { return c.text().contains(p); });
}
predicate F::regex(std::string pattern) {
  return predicate([re = std::regex(pattern)](const context& c) {
    auto t = c.text();
    return std::regex_search(t.begin(), t.end(), re);
  });
}
predicate F::private_chat() {
  return predicate([](const context& c) { return c.msg() && c.msg()->chat.type == "private"; });
}
predicate F::group_chat() {
  return predicate([](const context& c) {
    return c.msg() && (c.msg()->chat.type == "group" || c.msg()->chat.type == "supergroup");
  });
}
predicate F::channel() {
  return predicate([](const context& c) { return c.msg() && c.msg()->chat.type == "channel"; });
}
predicate F::media(media_kind kind) {
  return predicate([kind](const context& c) { return !c.callback() && c.msg() && kind_of(*c.msg()) == kind; });
}
predicate F::from(std::int64_t user_id) {
  return predicate([user_id](const context& c) { return c.user() && c.user()->id == user_id; });
}
predicate F::chat(std::int64_t chat_id) {
  return predicate([chat_id](const context& c) { return c.chat_id() == chat_id; });
}
predicate F::reply() {
  return predicate([](const context& c) { return c.msg() && c.msg()->reply_to_message; });
}
predicate F::callback_data_starts_with(std::string prefix) {
  return predicate([p = std::move(prefix)](const context& c) {
    return c.callback() && c.callback()->data.value_or("").starts_with(p);
  });
}

// ---------------------------------------------------------------- deep links

std::string deep_link(std::string_view bot_username, std::string_view payload) {
  bool ok = !payload.empty() && payload.size() <= 64 && std::ranges::all_of(payload, [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
  });
  if (!ok) throw std::invalid_argument("deep link payload must be 1..64 characters of A-Z a-z 0-9 _ -");
  return std::format("https://t.me/{}?start={}", bot_username, payload);
}

// ---------------------------------------------------------------- antiflood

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

// ---------------------------------------------------------------- i18n

i18n& i18n::add(std::string lang, std::string key, std::string text) {
  texts_[std::move(lang)].insert_or_assign(std::move(key), std::move(text));
  return *this;
}

i18n& i18n::load_json(std::string lang, std::string_view json_object) {
  auto& table = texts_[std::move(lang)];
  for (auto& [k, v] : json::fields(json_object)) table.insert_or_assign(std::move(k), std::move(v));
  return *this;
}

i18n& i18n::load_dir(const std::filesystem::path& dir) {
  for (auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".json") continue;
    std::ifstream f(entry.path(), std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(f), {}};
    load_json(entry.path().stem().string(), text);
  }
  return *this;
}

std::string i18n::get(std::string_view lang, std::string_view key) const {
  for (auto l : {lang, std::string_view(default_)}) {
    if (auto t = texts_.find(l); t != texts_.end())
      if (auto it = t->second.find(key); it != t->second.end()) return it->second;
  }
  return std::string(key);
}

std::string i18n::lang_of(const context& c) const {
  auto* u = c.user();
  if (!u || !u->language_code || u->language_code->empty()) return default_;
  auto code = *u->language_code;
  return code.substr(0, code.find('-'));
}

}  // namespace cbot::bot
