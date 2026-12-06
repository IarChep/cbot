module cbot.testing.bot;
import std;
import cbot.json;
import cbot.log;
import cbot.core;
import cbot.http.message;
import cbot.tg.api;
import cbot.storage;
import cbot.storage.database;
import cbot.storage.collection;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.bot.dedup;

namespace cbot::testing {

std::size_t test_threads() {
  if (const char* v = std::getenv("CBOT_TEST_THREADS")) {
    std::size_t n = 0;
    auto [p, ec] = std::from_chars(v, v + std::strlen(v), n);
    if (ec == std::errc() && n > 0) return n;
  }
  return 1;
}

namespace {

// What one shard dispatches with.
struct shard_state {
  tg::api api;
  std::unique_ptr<storage::shard_storage> storage;  // the roles default, cache and persistent: "memory"
  bot_data data;
  manager_set managers;  // c.manager<T>(); closed after the handlers and jobs
  jobs_t jobs;
  services env;
  dispatcher disp;
  event stop;

  shard_state(tg::transport t, std::unique_ptr<storage::shard_storage> s, bot_data d, i18n* texts, detail::router& routes)
      : api("TEST", std::move(t)),
        storage(std::move(s)),
        data(d),
        managers(*storage),
        env{.api = api, .db = &storage->db(), .managers = &managers, .storage = storage.get(), .data = &data, .texts = texts, .jobs = &jobs},
        disp(routes, env) {
    api.limits.enabled = false;  // tests send faster than Telegram allows
    jobs.attach(*data.jobs);
  }
};

// A shard's state over `url` (default and persistent) and "memory" (cache); inside shards::run every
// shard's open of "memory" shares one store.
task<std::unique_ptr<shard_state>> open_state(tg::transport t, i18n* texts, detail::router& routes, std::chrono::seconds dialog_timeout,
                                              std::string url) {
  std::map<std::string, std::string> roles{{"default", url}, {"cache", "memory"}, {"persistent", url}};
  auto s = co_await storage::shard_storage::open(std::move(roles), {});
  auto d = co_await open_bot_data(s->cols(), dialog_timeout);
  auto st = std::make_unique<shard_state>(std::move(t), std::move(s), d, texts, routes);
  st->env.dialog_timeout = dialog_timeout;
  co_return st;
}

thread_local shard_state* t_state = nullptr;  // the calling shard's (threads > 1)

// std::latch over a mutex. libstdc++ 16 waits on a std::latch (a ptrdiff_t counter, no futex) through
// a proxy inside libstdc++.so, which TSan does not instrument: when the waiter really sleeps (under
// load) TSan loses the happens-before of count_down() -> wait() and reports a race on what the latch
// publishes (a shard's state). A mutex and a condition variable it sees.
class visible_latch {
 public:
  explicit visible_latch(std::ptrdiff_t n) : n_(n) {}
  void count_down() {
    {
      std::lock_guard lock(m_);
      --n_;
    }
    cv_.notify_all();
  }
  void wait() {
    std::unique_lock lock(m_);
    cv_.wait(lock, [this] { return n_ <= 0; });
  }

 private:
  std::mutex m_;
  std::condition_variable cv_;
  std::ptrdiff_t n_;
};

// Before a shard's state goes: cancel its handlers and jobs and wait until they have ended.
task<void> close_state(shard_state& st) {
  co_await st.disp.close(std::chrono::milliseconds(0));
  co_await st.jobs.close();
  co_await st.managers.close();
}

task<void> fulfil(task<void> t, std::promise<void>& done) {
  try {
    co_await std::move(t);
    done.set_value();
  } catch (...) {
    done.set_exception(std::current_exception());
  }
}

}  // namespace

struct fake_bot::impl {
  std::size_t n;
  std::mutex mtx;  // replies and log: every shard's transport
  std::deque<std::string> replies;
  std::vector<sent> log;
  std::string lang = "en";
  std::atomic<std::int64_t> next_id{1};
  i18n texts;
  update_dedup dedup;  // as cbot::bot: a repeated update_id is dropped before routing
  detail::router routes;  // set up before any shard starts, then only read (shared, as in cbot::bot)

  // threads == 1
  std::optional<event_loop> loop;
  std::unique_ptr<shard_state> single;

  // threads > 1
  std::vector<shard_state*> states;
  std::vector<event_loop*> loops;
  std::chrono::seconds dialog_timeout;
  std::string storage;
  visible_latch started;
  std::optional<shards> rt;
  std::jthread runner;
  std::exception_ptr failed;
  std::atomic<bool> open_failed{false};

  impl(const fake_bot_options& o)
      : n(std::max<std::size_t>(o.threads, 1)), dialog_timeout(o.dialog_timeout), storage(o.storage), started(std::ptrdiff_t(n)) {
    routes.use_modules(o.modules);
    routes.set_bot_username(o.bot_username);
    if (!routes.has_command("cancel")) routes.add_cancel("cancel");  // as cbot::bot (cancel_command)
    if (!o.help_command.empty() && !routes.has_command(o.help_command)) routes.add_help(o.help_command);
    if (n == 1) {
      loop.emplace();
      single = loop->run(open_state(transport(), &texts, routes, dialog_timeout, storage));
      return;
    }
    states.assign(n, nullptr);
    loops.assign(n, nullptr);
    rt.emplace(shard_options{.threads = n});
    runner = std::jthread([this] {
      try {
        rt->run<void>([this](std::size_t i) { return shard_main(i); });
      } catch (...) {
        failed = std::current_exception();
      }
    });
    started.wait();
    if (open_failed.load()) {  // a shard could not open its state: every shard is stopping
      runner.join();
      std::rethrow_exception(failed);
    }
  }

  ~impl() {
    if (n == 1) {
      loop->run(close_state(*single));
      single.reset();
      return;
    }
    for (std::size_t i = 0; i < n; ++i) on_shard_thread(i, [] { t_state->stop.set(); });
    runner.join();
  }

  // Counts the shard as started once, also when its opening throws or is stopped (the frame goes).
  struct start_mark {
    visible_latch& l;
    bool done = false;
    void now() {
      if (!std::exchange(done, true)) l.count_down();
    }
    ~start_mark() { now(); }
  };

  task<void> shard_main(std::size_t i) {
    start_mark mark{started};
    std::unique_ptr<shard_state> own;
    try {
      own = co_await open_state(transport(), &texts, routes, dialog_timeout, storage);
    } catch (...) {
      open_failed.store(true);
      shards::current()->stop();  // the others would wait for updates forever
      throw;
    }
    auto& st = *own;
    t_state = &st;
    states[i] = &st;
    loops[i] = &event_loop::current();
    mark.now();
    co_await st.stop.wait();
    co_await close_state(st);
    t_state = nullptr;
  }

  // threads > 1: run `fn` on shard i's thread and wait for it (shards are idle in between calls)
  void on_shard_thread(std::size_t i, std::move_only_function<void()> fn) {
    std::promise<void> done;
    auto f = done.get_future();
    loops[i]->post([&fn, &done] {
      try {
        fn();
        done.set_value();
      } catch (...) {
        done.set_exception(std::current_exception());
      }
    });
    f.get();
  }

  void run_task(task<void> t) {
    if (n == 1) {
      loop->run(std::move(t));
      return;
    }
    std::promise<void> done;
    auto f = done.get_future();
    loops[0]->post([&] { spawn(fulfil(std::move(t), done)); });
    f.get();
  }

  tg::transport transport() {
    return [this](http::request r) -> task<http::response> { co_return respond(std::move(r)); };
  }

  http::response respond(http::request r) {
    auto method = r.target.substr(r.target.rfind('/') + 1);
    std::string result;
    {
      std::lock_guard lock(mtx);
      log.push_back({method, r.body});  // in the order the shards sent them
      if (!replies.empty()) {
        result = std::move(replies.front());
        replies.pop_front();
      }
    }
    if (result.empty()) result = default_result(method, r.body);
    return http::response{200, "OK", {}, std::format(R"({{"ok":true,"result":{}}})", result)};
  }

  std::string default_result(std::string_view method, std::string_view body) {
    if (method == "getMe") return R"({"id":42,"is_bot":true,"first_name":"bot","username":"test_bot"})";
    bool returns_message = method.starts_with("send") || method.starts_with("copy") ||
                           method.starts_with("forward") || method.starts_with("edit");
    if (!returns_message) return "true";
    std::string chat = body.starts_with('{') ? json::extract(body, "chat_id") : std::string();
    if (chat.empty() || chat.starts_with('"')) chat = "1";
    return std::format(R"({{"message_id":{},"date":0,"chat":{{"id":{},"type":"private"}}}})", next_id++, chat);
  }

  std::string user_json(std::int64_t user) const {
    return std::format(R"({{"id":{},"is_bot":false,"first_name":"User{}","language_code":{}}})", user, user,
                       json::serialize(lang));
  }
  static std::string chat_json(std::int64_t chat) {
    return chat < 0 ? std::format(R"({{"id":{},"type":"supergroup","title":"group"}})", chat)
                    : std::format(R"({{"id":{},"type":"private"}})", chat);
  }

  void push(tg::update u, std::string raw) {
    if (!dedup.first_time(u.update_id)) {
      log::debug("dropped repeated update {}", u.update_id);
      return;
    }
    if (n == 1) {
      single->disp.push(std::move(u), std::move(raw));
      return;
    }
    loops[0]->post([u = std::move(u), raw = std::move(raw)]() mutable { route_update(std::move(u), std::move(raw)); });
  }

  void push_json(const std::string& json) {
    auto u = json::parse<tg::update>(json);
    if (!u) throw std::invalid_argument("fake_bot: bad update JSON: " + u.error());
    push(std::move(*u), json);
  }

  std::vector<sent> take_log() {
    std::lock_guard lock(mtx);
    return std::exchange(log, {});
  }
  void clear_log() {
    std::lock_guard lock(mtx);
    log.clear();
  }
};

namespace {

// Shard 0: waits until every shard is idle. A check travels the same queue as the updates shard 0
// routed before it, so it cannot overtake them; the second pass confirms nothing moved meanwhile.
task<void> settle_all() {
  auto n = shard_count();
  for (int pass = 0; pass < 2; ++pass)
    for (std::size_t j = 0; j < n; ++j) {
      bool idle = co_await on_shard(j, []() -> task<bool> { co_return co_await t_state->disp.idle(std::chrono::seconds(10)); });
      if (!idle) throw std::logic_error("fake_bot: handlers still running after 10 s");
    }
}

task<std::size_t> count_in_flight() {
  std::size_t total = 0;
  for (std::size_t j = 0; j < shard_count(); ++j)
    total += co_await on_shard(j, []() { return t_state->disp.in_flight(); });
  co_return total;
}

}  // namespace

fake_bot::fake_bot(fake_bot_options o) : p_(std::make_unique<impl>(o)) {}
fake_bot::~fake_bot() = default;

std::size_t fake_bot::threads() const noexcept { return p_->n; }

std::vector<sent> fake_bot::publish_commands(void* shard_modules) {
  p_->clear_log();
  run(p_->routes.publish_commands(env().api, shard_modules));
  return settle();
}
cbot::services& fake_bot::env() { return p_->n == 1 ? p_->single->env : p_->states[0]->env; }
storage::database& fake_bot::db() { return *(p_->n == 1 ? p_->single->env.db : p_->states[0]->env.db); }
bot_data& fake_bot::data() { return p_->n == 1 ? p_->single->data : p_->states[0]->data; }
storage::shard_storage& fake_bot::storage() { return *(p_->n == 1 ? p_->single->storage : p_->states[0]->storage); }

void fake_bot::configure(std::function<void(cbot::services&)> f) {
  if (p_->n == 1) {
    f(p_->single->env);
    return;
  }
  for (std::size_t i = 0; i < p_->n; ++i) p_->on_shard_thread(i, [&f] { f(t_state->env); });
}

void fake_bot::on_each_shard(std::function<task<void>(std::size_t, cbot::services&)> f) {
  if (p_->n == 1) {
    p_->loop->run(f(0, p_->single->env));
    return;
  }
  for (std::size_t i = 0; i < p_->n; ++i) {
    std::promise<void> done;
    auto finished = done.get_future();
    p_->on_shard_thread(i, [&f, &done, i] { spawn(fulfil(f(i, t_state->env), done)); });
    finished.get();  // rethrows a failure
  }
}

cbot::dispatcher& fake_bot::dispatch() {
  if (p_->n != 1) throw std::logic_error("fake_bot::dispatch(): one thread only (use in_flight / shutdown)");
  return p_->single->disp;
}
event_loop& fake_bot::loop() {
  if (p_->n != 1) throw std::logic_error("fake_bot::loop(): one thread only (use run)");
  return *p_->loop;
}

void fake_bot::run_task(task<void> t) { p_->run_task(std::move(t)); }

std::size_t fake_bot::in_flight() {
  if (p_->n == 1) return p_->single->disp.in_flight();
  return run(count_in_flight());
}

std::uint64_t fake_bot::dropped_updates() const noexcept { return p_->dedup.dropped(); }

void fake_bot::shutdown() {
  if (p_->n == 1) {
    p_->single->disp.shutdown();
    return;
  }
  for (std::size_t i = 0; i < p_->n; ++i) p_->on_shard_thread(i, [] { t_state->disp.shutdown(); });
}

void fake_bot::language(std::string code) { p_->lang = std::move(code); }
void fake_bot::reply_with(std::string result_json) {
  std::lock_guard lock(p_->mtx);
  p_->replies.push_back(std::move(result_json));
}

void fake_bot::push_text(std::string text, std::int64_t chat, std::int64_t user) {
  auto id = p_->next_id++;
  p_->push_json(std::format(R"({{"update_id":{},"message":{{"message_id":{},"date":0,"chat":{},"from":{},"text":{}}}}})",
                            id, id, impl::chat_json(chat), p_->user_json(user), json::serialize(text)));
}

std::vector<sent> fake_bot::settle() {
  if (p_->n == 1) {
    if (!p_->loop->run(p_->single->disp.idle(std::chrono::seconds(10))))
      throw std::logic_error("fake_bot: handlers still running after 10 s");
  } else {
    run(settle_all());
  }
  return p_->take_log();
}

std::vector<sent> fake_bot::interrupted_dialogs() {
  p_->clear_log();
  if (p_->n == 1)
    run(p_->single->disp.report_interrupted_dialogs());
  else
    run([]() -> task<void> { co_await t_state->disp.report_interrupted_dialogs(); }());
  return settle();
}

std::vector<sent> fake_bot::document(std::string file_id, std::string file_name, std::int64_t chat, std::int64_t user) {
  p_->clear_log();
  auto id = p_->next_id++;
  p_->push_json(std::format(
      R"({{"update_id":{},"message":{{"message_id":{},"date":0,"chat":{},"from":{},"document":{{"file_id":{},"file_unique_id":{},"file_name":{}}}}}}})",
      id, id, impl::chat_json(chat), p_->user_json(user), json::serialize(file_id), json::serialize("u" + file_id), json::serialize(file_name)));
  return settle();
}

std::vector<sent> fake_bot::text(std::string text, std::int64_t chat, std::int64_t user) {
  p_->clear_log();
  push_text(std::move(text), chat, user);
  return settle();
}

// The inline keyboard of a sent message (one type for both readers below: GCC 16's reflection mixes
// up two local classes of the same name).
struct with_keyboard {
  std::optional<tg::inline_keyboard_markup> reply_markup;
};

std::vector<std::pair<std::string, std::string>> buttons(const sent& s) {
  std::vector<std::pair<std::string, std::string>> out;
  auto m = json::parse<with_keyboard>(s.json);
  if (!m || !m->reply_markup) return out;
  for (auto& row : m->reply_markup->inline_keyboard)
    for (auto& b : row)
      if (b.callback_data) out.emplace_back(b.text, *b.callback_data);
  return out;
}

std::vector<std::string> callback_data(const sent& s) {
  std::vector<std::string> out;
  auto m = json::parse<with_keyboard>(s.json);
  if (!m || !m->reply_markup) return out;
  for (auto& row : m->reply_markup->inline_keyboard)
    for (auto& b : row)
      if (b.callback_data) out.push_back(*b.callback_data);
  return out;
}

std::vector<sent> fake_bot::press(std::string callback_data, std::int64_t chat, std::int64_t user) {
  p_->clear_log();
  auto id = p_->next_id++;
  p_->push_json(std::format(
      R"({{"update_id":{},"callback_query":{{"id":"cb{}","from":{},"chat_instance":"ci","data":{},)"
      R"("message":{{"message_id":{},"date":0,"chat":{},"from":{{"id":42,"is_bot":true,"first_name":"bot"}},"text":"buttons"}}}}}})",
      id, id, p_->user_json(user), json::serialize(callback_data), id, impl::chat_json(chat)));
  return settle();
}

std::vector<sent> fake_bot::feed_json(std::string update_json) {
  p_->clear_log();
  p_->push_json(update_json);
  return settle();
}

std::vector<sent> fake_bot::feed(tg::update u) {
  p_->clear_log();
  p_->push(std::move(u), "{}");
  return settle();
}

}  // namespace cbot::testing
