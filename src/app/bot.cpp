module cbot.app;
import std;
import cbot.error;
import cbot.log;
import cbot.net;
import cbot.http.client;
import cbot.tls.config;
import cbot.tg.api;
import cbot.tg.updates;
import cbot.storage.database;
import cbot.storage.open;
import cbot.config;
import cbot.bot.router;
import cbot.bot.dispatcher;

namespace cbot {

struct bot::impl {
  config cfg;
  std::vector<std::string> migrations;
  std::vector<std::move_only_function<net::task<void>(bot&)>> startup, shutdown;
  net::event stop;
};

bot::bot(config cfg) : p_(std::make_unique<impl>()) { p_->cfg = std::move(cfg); }
bot::bot(std::string token) : bot(config{.token = std::move(token)}) {}
bot::~bot() = default;

bot& bot::on_startup(std::move_only_function<net::task<void>(bot&)> f) {
  p_->startup.push_back(std::move(f));
  return *this;
}
bot& bot::on_shutdown(std::move_only_function<net::task<void>(bot&)> f) {
  p_->shutdown.push_back(std::move(f));
  return *this;
}
bot& bot::migrate(std::vector<std::string> steps) {
  p_->migrations = std::move(steps);
  return *this;
}
const config& bot::settings() const noexcept { return p_->cfg; }

namespace {

log::level level_of(std::string_view s) {
  if (s == "debug") return log::level::debug;
  if (s == "warn") return log::level::warn;
  if (s == "error") return log::level::error;
  return log::level::info;
}

// /cancel outside a dialog: forget the FSM state (a running ask() is cancelled by the dispatcher).
net::task<void> cancel_state(context& c) {
  bool had = c.has_chat() && c.has_user() && c.env().db && !(co_await c.state().current()).empty();
  if (had) co_await c.state().clear();
  co_await c.reply(c.tr(had ? "cbot.cancelled" : "cbot.nothing_to_cancel"));
}

}  // namespace

int bot::run() {
  try {
    auto& cfg = p_->cfg;
    validate(cfg);
    log::set_level(level_of(cfg.log_level));
    net::event_loop loop;
    loop.stop_on_interrupt();
    // first Ctrl+C: stop taking updates and let running handlers finish; the second stops at once
    loop.on_interrupt([this] { p_->stop.set(); });
    http::client client(tls::tls_config{cfg.ca_file});
    tg::api api(cfg.token, tg::make_transport(client));
    api.default_parse_mode = cfg.parse_mode;
    api_ = &api;
    loop.run(serve(*p_));
    api_ = nullptr;
    db_ = nullptr;
    log::info("stopped");
    return 0;
  } catch (const config_error& e) {
    log::error("{}", e.what());  // a user mistake: the message is enough, no stack trace
  } catch (...) {
    log::exception(std::current_exception());
  }
  api_ = nullptr;
  db_ = nullptr;
  return 1;
}

net::task<void> bot::serve(impl& p) {
  auto& cfg = p.cfg;
  auto& api = *api_;
  auto db = co_await storage::open_storage(cfg.storage);
  db_ = &db;
  if (!p.migrations.empty()) co_await db.migrate(p.migrations);
  co_await jobs.start(*this, db);  // persistent jobs: overdue ones run now
  me_ = std::make_shared<const tg::user>(co_await api.get_me());
  set_bot_username(me_->username.value_or(""));
  if (!cancel_command.empty() && !has_command(cancel_command))
    add_command(cancel_command, {}, [](context& c) { return cancel_state(c); }, {});
  try {
    co_await publish_commands(api);  // the "/" menu in Telegram clients
  } catch (const std::exception& e) {
    log::warn("setMyCommands failed: {}", e.what());
  }

  services env{.api = api,
               .db = &db,
               .texts = &texts,
               .jobs = &jobs,
               .owner = this,
               .dialog_timeout = std::chrono::seconds(cfg.dialog_timeout_s),
               .cancel_command = cancel_command};
  dispatcher disp(*this, env);
  for (auto& f : p.startup) co_await f(*this);

  std::stop_source stop_polling;
  auto sink = [&](tg::update u, std::string raw) { disp.push(std::move(u), std::move(raw)); };
  log::info("running as @{} ({}, storage {})", me_->username.value_or("?"),
            cfg.mode == run_mode::polling ? "polling" : "webhook", cfg.storage.substr(0, cfg.storage.find(':')));
  std::shared_ptr<tg::webhook_receiver> receiver;
  if (cfg.mode == run_mode::polling) {
    tg::polling_options opts;  // named: GCC 16 ICEs on braced temporaries in looping coroutines
    opts.stop = stop_polling.get_token();
    net::spawn(tg::run_polling(api, sink, std::move(opts)));
  } else {
    receiver = std::make_shared<tg::webhook_receiver>(api, cfg.webhook, sink);
    net::spawn([receiver]() -> net::task<void> { co_await receiver->run(); });
  }

  co_await p.stop.wait();
  stop_polling.request_stop();
  log::info("stopping: finishing {} update(s) in progress (Ctrl+C again to force)", disp.in_flight());
  disp.shutdown();
  if (!co_await disp.idle(std::chrono::seconds(10))) log::warn("gave up waiting for {} update(s)", disp.in_flight());
  for (auto& f : p.shutdown) co_await f(*this);
}

}  // namespace cbot
