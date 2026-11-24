module cbot.bot.dispatcher;
import std;
import cbot.core;
import cbot.log;
import cbot.tg.api;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.queue;
import cbot.bot.update_info;

namespace cbot {

namespace {

std::optional<std::pair<std::int64_t, std::int64_t>> dialog_key(const tg::update& u) {
  auto i = inspect(u);
  if (!i.chat || !i.from) return std::nullopt;
  return std::pair(i.chat->id, i.from->id);
}

}  // namespace

// One handler run. It parks in waiters_ while its handler waits in ask().
struct dispatcher::session final : dialog_hooks {
  dispatcher* d;
  context ctx;
  event changed;  // parked again, or finished
  event resume;   // the next update (or a cancellation) is there
  std::optional<dialog_cancelled::why> cancelled;
  bool done = false;
  std::weak_ptr<session> self;

  // The limit of active time (spec I.5): a loop timer stops the handler's scope; while it waits in
  // ask() the timer is off and the time left is kept.
  scope* handler_scope = nullptr;
  timer_id timer = 0;
  clock::time_point deadline{};
  clock::duration left{};
  bool limited = false;
  bool timed_out = false;

  session(dispatcher& disp, services& s, tg::update u, std::string raw) : d(&disp), ctx(s, std::move(u), std::move(raw)) {}
  ~session() { disarm(); }

  key my_key() const { return key(ctx.chat_id(), ctx.user().id); }

  void arm() {
    if (!limited || timer || !handler_scope) return;
    auto& loop = event_loop::current();
    deadline = loop.now() + left;
    timer = loop.add_timer(deadline, [this] {
      timer = 0;
      timed_out = true;
      if (handler_scope) handler_scope->request_stop();
    });
  }
  void disarm() {
    if (!timer) return;
    auto& loop = event_loop::current();
    loop.cancel_timer(timer);
    timer = 0;
    left = std::max(clock::duration::zero(), deadline - loop.now());
  }
  void set_time_limit(std::chrono::milliseconds limit) override {
    disarm();
    limited = limit.count() > 0;
    left = limit;
    arm();
  }

  task<void> next_update() override {
    if (cancelled) throw dialog_cancelled(*cancelled);
    disarm();  // waiting for the user is not the handler's time
    struct rearm {
      session* s;
      ~rearm() { s->arm(); }
    } on_return{this};
    auto k = my_key();
    d->waiters_[k] = self.lock();
    resume.reset();
    changed.set();  // the queue moves on: a parked dialog is not in flight
    auto timeout = ctx.env().dialog_timeout;
    bool woke = true;
    if (timeout.count() > 0)
      woke = co_await resume.wait(std::chrono::duration_cast<std::chrono::milliseconds>(timeout));
    else
      co_await resume.wait();
    if (!woke) {
      if (auto it = d->waiters_.find(k); it != d->waiters_.end() && it->second.get() == this) d->waiters_.erase(it);
      throw dialog_cancelled(dialog_cancelled::why::timeout);
    }
    if (cancelled) throw dialog_cancelled(*cancelled);
  }
};

namespace {
thread_local dispatcher* t_dispatcher = nullptr;
thread_local std::size_t t_round_robin = 0;
}  // namespace

dispatcher::dispatcher(router& root, services& s) : root_(&root), s_(&s) { t_dispatcher = this; }

dispatcher::~dispatcher() {
  shutdown();
  if (t_dispatcher == this) t_dispatcher = nullptr;
}

dispatcher* dispatcher::current() noexcept { return t_dispatcher; }

void route_update(tg::update u, std::string raw) {
  auto* s = shards::current();
  std::size_t to = 0;
  if (s && s->size() > 1) {
    auto key = update_queue::key_of(u);
    to = key ? shard_of(*key, s->size()) : t_round_robin++ % s->size();
  }
  if (!s || to == shard_id()) {
    if (!t_dispatcher) throw std::logic_error("route_update: no dispatcher on this shard");
    t_dispatcher->push(std::move(u), std::move(raw));
    return;
  }
  s->send(to, [u = std::move(u), raw = std::move(raw)]() mutable {
    if (t_dispatcher) t_dispatcher->push(std::move(u), std::move(raw));
  });
}

void dispatcher::push(tg::update u, std::string raw) {
  if (stopped_) return;
  auto k = update_queue::key_of(u);
  queue_.push(k, [this, u = std::move(u), raw = std::move(raw)]() mutable -> task<void> {
    co_await handle(std::move(u), std::move(raw));
  });
}

task<void> dispatcher::run_session(std::shared_ptr<session> s) {
  s->limited = s_->handler_timeout.count() > 0;
  s->left = s_->handler_timeout;
  // the handler runs in its own scope, so its time limit stops it alone (stopped, not an exception)
  bool ran = co_await stopped_as_optional(scope::run([this, s](scope& sc) -> task<void> {
    s->handler_scope = &sc;
    s->arm();
    sc.spawn(root_->dispatch(s->ctx));
    co_return;
  }));
  s->disarm();
  s->handler_scope = nullptr;
  if (ran && s->timed_out) co_await root_->report_failure(s->ctx, std::make_exception_ptr(handler_timeout()));
  s->done = true;
  s->changed.set();
}

task<void> dispatcher::close(std::chrono::milliseconds grace) {
  shutdown();
  if (grace.count() > 0 && !co_await idle(grace)) log::warn("gave up waiting for {} update(s)", in_flight());
  queue_.tasks().request_stop();
  co_await queue_.tasks().join();
}

void dispatcher::shutdown() {
  stopped_ = true;
  for (auto& [k, s] : std::exchange(waiters_, {})) {
    s->cancelled = dialog_cancelled::why::shutdown;
    s->resume.set();
  }
}

task<void> dispatcher::handle(tg::update u, std::string raw) {
  auto k = dialog_key(u);
  auto it = k ? waiters_.find(*k) : waiters_.end();
  if (it == waiters_.end()) {
    co_await start(std::move(u), std::move(raw));
    co_return;
  }
  auto s = it->second;
  context c(*s_, u, raw);  // for the root middleware (antiflood, counters see the answer too)
  co_await root_->dispatch(c, [&](context& ctx) { return answer(s, ctx, std::move(u), std::move(raw)); });
}

task<void> dispatcher::start(tg::update u, std::string raw) {
  auto s = std::make_shared<session>(*this, *s_, std::move(u), std::move(raw));
  s->self = s;
  detail::context_access::set_dialog(s->ctx, s.get());
  queue_.tasks().spawn(run_session(s));
  co_await s->changed.wait();  // finished or parked in ask()
}

task<void> dispatcher::answer(std::shared_ptr<session> s, context& c, tg::update u, std::string raw) {
  detail::context_access::parse_command(c, root_->bot_username());
  auto cmd = std::string(c.command());
  if (!cmd.empty() && cmd == s_->cancel_command) {
    co_await cancel(s, dialog_cancelled::why::command);
    co_await c.reply(c.tr("cbot.cancelled"));
    co_return;
  }
  if (!cmd.empty() && root_->has_command(cmd)) {  // any other command ends the dialog, then runs
    co_await cancel(s, dialog_cancelled::why::command);
    co_await root_->route(c);
    co_return;
  }
  waiters_.erase(s->my_key());
  detail::context_access::replace_update(s->ctx, std::move(u), std::move(raw));
  s->changed.reset();
  s->resume.set();
  co_await s->changed.wait();
  detail::context_access::set_answered(c, s->ctx.answered());  // a press ask() took is already answered
}

task<void> dispatcher::cancel(std::shared_ptr<session> s, dialog_cancelled::why why) {
  waiters_.erase(s->my_key());
  s->cancelled = why;
  s->changed.reset();
  s->resume.set();
  co_await s->changed.wait();  // finished (or parked again, if the handler caught it and asked again)
}

}  // namespace cbot
