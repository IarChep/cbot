module cbot.app;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.http.client;
import cbot.tls.config;
import cbot.tg.api;
import cbot.tg.updates;
import cbot.storage.database;
import cbot.storage.roles;
import cbot.storage.collection;
import cbot.config;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.bot.dedup;
import cbot.storage;
import cbot.button;

namespace cbot {

struct detail::runtime::impl {
  config cfg;
  std::vector<std::string> migrations;
  std::vector<std::move_only_function<task<void>(detail::runtime&)>> startup, shutdown;
  event stop;  // shard 0: the first Ctrl+C
  update_dedup dedup;  // shard 0: update ids already taken (webhook retries, polling restarts)

  // While running. A per-shard slot is touched only by its own shard's thread.
  std::size_t n = 1;
  std::vector<event*> signal;                 // shard j: shard 0 says "go", later "stop"
  std::vector<int> signalled;                 // shard j: signals sent before its event existed
  std::size_t acks = 0;                       // shard 0: shards that reported
  event all_acked;                            // shard 0

  // shard 0 -> shard j: set j's event (or remember it until j waits)
  void notify(std::size_t j) {
    shards::current()->send(j, [this, j] {
      ++signalled[j];
      if (signal[j]) signal[j]->set();
    });
  }
  // shard j -> shard 0
  void ack() {
    shards::current()->send(0, [this] {
      if (++acks == n - 1) all_acked.set();
    });
  }
  task<void> wait_signal(std::size_t j, int count) {
    while (signalled[j] < count) {
      signal[j]->reset();
      co_await signal[j]->wait();
    }
  }
};

detail::runtime::runtime(config cfg) : p_(std::make_unique<impl>()) { p_->cfg = std::move(cfg); }
detail::runtime::runtime(std::string token) : runtime(config{.token = std::move(token)}) {}
detail::runtime::~runtime() = default;

detail::runtime& detail::runtime::on_startup(std::move_only_function<task<void>(detail::runtime&)> f) {
  p_->startup.push_back(std::move(f));
  return *this;
}
detail::runtime& detail::runtime::on_shutdown(std::move_only_function<task<void>(detail::runtime&)> f) {
  p_->shutdown.push_back(std::move(f));
  return *this;
}
detail::runtime& detail::runtime::migrate(std::vector<std::string> steps) {
  p_->migrations = std::move(steps);
  return *this;
}
const config& detail::runtime::settings() const noexcept { return p_->cfg; }

namespace {

log::level level_of(std::string_view s) {
  if (s == "debug") return log::level::debug;
  if (s == "warn") return log::level::warn;
  if (s == "error") return log::level::error;
  return log::level::info;
}

// /cancel outside a dialog: forget the FSM state (a running ask() is cancelled by the dispatcher).
task<void> cancel_state(context& c) {
  bool had = c.has_chat() && c.has_user() && c.env().db && !(co_await c.state().current()).empty();
  if (had) co_await c.state().clear();
  co_await c.reply(c.tr(had ? "cbot.cancelled" : "cbot.nothing_to_cancel"));
}

}  // namespace

int detail::runtime::run() {
  try {
    auto& cfg = p_->cfg;
    validate(cfg);
    log::set_level(level_of(cfg.log_level));
    // read by every shard, so set before they start
    set_button_alphabet(cfg.callback_alphabet == "ascii"       ? alphabet::ascii
                        : cfg.callback_alphabet == "printable" ? alphabet::printable
                                                               : alphabet::utf8);
    set_button_secret(cfg.button_secret);
    auto& p = *p_;
    p.n = thread_count(cfg);
    p.signal.assign(p.n, nullptr);
    p.signalled.assign(p.n, 0);
    p.acks = 0;
    check_role_schemes(storage_roles(cfg), storage::provider_schemes());  // a typo in a URL scheme: before any shard
    api_.assign(p.n, nullptr);
    db_.assign(p.n, nullptr);
    data_.assign(p.n, nullptr);
    managers_.assign(p.n, nullptr);
    if (hooks_.prepare) hooks_.prepare(p.n);
    shards rt({.threads = p.n,
               .pin = cfg.pin_threads,
               .blocking_threads = std::size_t(cfg.blocking_threads),
               .idle_poll = std::chrono::microseconds(cfg.idle_poll_us)});
    rt.run<void>([this](std::size_t i) { return serve(*p_, i); });
    api_.clear();
    db_.clear();
    data_.clear();
    managers_.clear();
    log::info("stopped");
    return 0;
  } catch (const config_error& e) {
    log::error("{}", e.what());  // a user mistake: the message is enough, no stack trace
  } catch (...) {
    log::exception(std::current_exception());
  }
  api_.clear();
  db_.clear();
  data_.clear();
  managers_.clear();
  return 1;
}

// What one shard owns while it runs, declared in construction order so that the storage goes
// last. It lives outside serve_shard(): on a hard stop (second Ctrl+C, a failing shard) serve()
// still closes the handlers and jobs before the storage they use is destroyed.
struct detail::runtime::shard_parts {
  event signal;  // shard 0 says "go", later "stop" (shards j > 0)
  std::optional<http::client> client;
  std::optional<tg::api> api;
  std::unique_ptr<storage::shard_storage> storage;  // every role of the config, opened on this shard
  std::optional<bot_data> data;                     // the library's collections
  std::optional<manager_set> managers;              // c.manager<T>(): closed after the modules, before the storage
  std::optional<jobs_t> own_jobs;
  jobs_t* jobs = nullptr;  // this shard's scheduler, once attached
  std::optional<router> copy;
  std::optional<services> env;
  std::optional<dispatcher> disp;
  bool hooked = false;  // hooks_.start ran: hooks_.stop is due
};

namespace {
// The config's "collections" as the storage reads them.
std::map<std::string, storage::collection_settings> collection_settings_of(const config& c) {
  std::map<std::string, storage::collection_settings> out;
  for (auto& [name, col] : c.collections)
    out[name] = {.role = col.role, .table = col.table, .prefix = col.prefix, .ttl_s = col.ttl_s, .schema = col.schema};
  return out;
}
}  // namespace

task<void> detail::runtime::serve(impl& p, std::size_t i) {
  shard_parts s;
  p.signal[i] = &s.signal;
  std::exception_ptr failure;
  bool stopped = false;
  try {
    stopped = !co_await stopped_as_optional(serve_shard(p, i, s));
  } catch (...) {
    failure = std::current_exception();
  }
  if (failure || stopped) {
    if (failure) shards::current()->stop();  // a shard that cannot start would leave the others waiting
    // stopped handlers and jobs end now, while the storage is still open (unstoppable: this shard
    // is stopping, and the closing must still run)
    if (s.disp) co_await detail::unstoppable(s.disp->close(std::chrono::milliseconds(0)));
    if (s.jobs) co_await detail::unstoppable(s.jobs->close());
    if (s.hooked) co_await detail::unstoppable(hooks_.stop(i));
    if (s.managers) co_await detail::unstoppable(s.managers->close());  // write-behind: the last flush
  }
  p.signal[i] = nullptr;
  if (failure) std::rethrow_exception(failure);
  if (stopped) co_await just_stopped();
}

// One shard. Shard 0 opens storage first (migrations, persistent jobs, getMe, the command menu),
// then lets the others start, waits until each has its dispatcher, and only then takes updates
// (polling or webhook) and routes each to the shard of its chat. Ctrl+C on shard 0 stops every
// shard: stop taking updates, finish running handlers (up to 10 s), shutdown hooks.
task<void> detail::runtime::serve_shard(impl& p, std::size_t i, shard_parts& s) {
  auto& cfg = p.cfg;
  if (i == 0) {
    auto& loop = event_loop::current();
    loop.stop_on_interrupt();
    // first Ctrl+C: stop taking updates and let running handlers finish; the second cancels all
    loop.on_interrupt([&p, &loop] {
      p.stop.set();
      loop.on_interrupt([] { shards::current()->stop(); });
    });
  } else {
    co_await p.wait_signal(i, 1);  // shard 0 has set things up
  }

  s.client.emplace(tls::tls_config{cfg.ca_file});
  s.api.emplace(cfg.token, tg::make_transport(*s.client));
  auto& api = *s.api;
  api.default_parse_mode = cfg.parse_mode;
  api_[i] = &api;

  // every role on every shard (memory: one store shared by the shards, its provider's own business)
  s.storage = co_await storage::shard_storage::open(storage_roles(cfg), collection_settings_of(cfg));
  auto& db = s.storage->db();
  db_[i] = &db;
  s.data.emplace(co_await open_bot_data(s.storage->cols(), std::chrono::seconds(cfg.dialog_timeout_s)));
  data_[i] = &*s.data;
  s.managers.emplace(*s.storage);
  managers_[i] = &*s.managers;

  if (i == 0) {
    // a role "cache" is meant to be lost; any other in memory is lost by surprise (storage spec 7.1)
    for (auto& [role, url] : storage_roles(cfg))
      if (role != "cache" && (url == "memory" || url.starts_with("memory?")))
        log::warn("storage role '{}' is memory: nothing survives a restart", role);
    if (!p.migrations.empty()) co_await db.migrate(p.migrations);
    jobs.set_owner(*this);
    jobs.attach(*s.data->jobs);  // stored jobs are resumed once every shard has its scheduler
    s.jobs = &jobs;
    me_ = std::make_shared<const tg::user>(co_await api.get_me());
    set_bot_username(me_->username.value_or(""));
    if (!cancel_command.empty() && !has_command(cancel_command))
      add_command(cancel_command, {}, [](context& c) { return cancel_state(c); }, {});
    if (!cfg.help_command.empty() && !has_command(cfg.help_command)) add_help(cfg.help_command);
    check_module_clashes();  // a module and b.command(...) with one command: a start error
    check_dialog_hooks();    // on_dialog_interrupted("<command>") of a command the bot lacks
    for (std::size_t j = 1; j < p.n; ++j) p.notify(j);  // the router is final: others clone it
  } else {
    s.own_jobs.emplace(jobs, jobs_t::fork_of);
    s.own_jobs->attach(*s.data->jobs);
    s.jobs = &*s.own_jobs;
  }

  if (i != 0) s.copy.emplace(static_cast<const router&>(*this).clone());  // shard 0 dispatches through the bot
  router& routes = s.copy ? *s.copy : *this;
  s.env.emplace(services{.api = api,
                         .db = &db,
                         .managers = &*s.managers,
                         .storage = s.storage.get(),
                         .data = &*s.data,
                         .texts = &texts,
                         .jobs = s.jobs,
                         .owner = this,
                         .dialog_timeout = std::chrono::seconds(cfg.dialog_timeout_s),
                         .cancel_command = cancel_command,
                         .handler_timeout = std::chrono::seconds(cfg.handler_timeout_s)});
  if (hooks_.start) {
    co_await hooks_.start(i, *s.env);  // modules made and started before this shard takes updates
    s.hooked = true;
  }
  if (i == 0) {
    try {
      co_await publish_commands(api, s.env->modules);  // the "/" menu, without switched-off modules
    } catch (const std::exception& e) {
      log::warn("setMyCommands failed: {}", e.what());
    }
  }
  s.disp.emplace(routes, *s.env);
  auto& disp = *s.disp;

  if (i != 0) {
    p.ack();                       // ready for updates
    co_await p.wait_signal(i, 2);  // stop: finish handlers (up to 10 s), cancel the rest, then jobs
    co_await disp.close(std::chrono::seconds(10));
    co_await s.jobs->close();
    if (s.hooked) {
      s.hooked = false;
      co_await hooks_.stop(i);
    }
    co_await s.managers->close();
    p.ack();
    co_return;  // storage closes in serve(), after everything that used it has ended
  }

  if (p.n > 1) co_await p.all_acked.wait();  // every shard has its dispatcher and scheduler
  co_await jobs.resume_stored();             // persistent jobs: overdue ones run now, each on its shard
  co_await disp.report_interrupted_dialogs();  // dialogs the last run left: on_dialog_interrupted, each on its shard
  for (auto& f : p.startup) co_await f(*this);

  std::stop_source stop_polling;
  auto sink = [&p](tg::update u, std::string raw) {
    if (p.dedup.first_time(u.update_id))
      route_update(std::move(u), std::move(raw));
    else
      log::debug("dropped repeated update {}", u.update_id);
  };
  cbot::scope intake(cbot::scope::errors::log);  // polling / webhook: joined before the dispatchers close
  log::info("running as @{} ({}, storage {}, {} shard(s))", me_->username.value_or("?"),
            cfg.mode == run_mode::polling ? "polling" : "webhook", [&] {
              auto u = storage_roles(cfg).at("default");
              return u.substr(0, u.find(':'));
            }(), p.n);
  std::shared_ptr<tg::webhook_receiver> receiver;
  if (cfg.mode == run_mode::polling) {
    tg::polling_options opts;  // named: GCC 16 ICEs on braced temporaries in looping coroutines
    opts.stop = stop_polling.get_token();
    intake.spawn(tg::run_polling(api, sink, std::move(opts)));
  } else {
    receiver = std::make_shared<tg::webhook_receiver>(api, cfg.webhook, sink);
    intake.spawn(receiver->run());
  }

  co_await p.stop.wait();
  stop_polling.request_stop();
  intake.request_stop();
  co_await intake.join();  // no update arrives after this
  if (auto n = p.dedup.dropped()) log::info("dropped {} repeated update(s)", n);
  log::info("stopping: finishing update(s) in progress (Ctrl+C again to force)");
  p.acks = 0;
  p.all_acked.reset();
  for (std::size_t j = 1; j < p.n; ++j) p.notify(j);
  co_await disp.close(std::chrono::seconds(10));
  if (p.n > 1) co_await p.all_acked.wait();  // every shard has closed its dispatcher and jobs
  for (auto& f : p.shutdown) co_await f(*this);
  co_await jobs.close();  // shutdown hooks may still schedule; storage closes after this
  if (s.hooked) {
    s.hooked = false;
    co_await hooks_.stop(0);
  }
  co_await s.managers->close();
}

}  // namespace cbot
