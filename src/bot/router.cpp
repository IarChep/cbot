module cbot.bot.router;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.tg.api;
import cbot.bot.context;

namespace cbot {

std::string describe(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception& x) {
    return x.what();
  } catch (...) {
    return "unknown exception";
  }
}

task<void> next::operator()() const {
  if (*called_) throw std::logic_error("next() called twice");
  *called_ = true;
  co_await run(*ch_, i_);
}

task<void> next::around(context& c, std::copyable_function<task<void>(context&, next)>& mw,
                        std::move_only_function<task<void>()> last) {
  chain ch;
  ch.own = &mw;
  ch.last = std::move(last);
  ch.c = &c;
  co_await run(ch, 0);
}

task<void> next::run(chain& ch, std::size_t i) {
  bool called = false;
  if (ch.own && i == 0) {
    co_await (*ch.own)(*ch.c, next(ch, 1, called));
    co_return;
  }
  for (auto j = ch.own ? i - 1 : i; j < ch.module_mw.size(); ++j, ++i) {
    auto& m = ch.module_mw[j];
    if (ch.enabled && !ch.enabled(ch.mods, m.module)) continue;
    co_await m.call(ch.mods, *ch.c, next(ch, i + 1, called));
    co_return;
  }
  co_await ch.last();
}

}  // namespace cbot

namespace cbot::detail {

namespace {

using mentry = module_rules::entry;

const mentry* find_key(std::span<const mentry> es, std::string_view key) {
  auto it = std::ranges::lower_bound(es, key, {}, &mentry::key);
  return it != es.end() && it->key == key ? &*it : nullptr;
}
const mentry* find_button(std::span<const mentry> es, std::uint16_t id) {
  auto it = std::ranges::lower_bound(es, id, {}, &mentry::button);
  return it != es.end() && it->button == id ? &*it : nullptr;
}

template <class F>
task<void> logged(F f) {
  try {
    co_await f();
  } catch (...) {
    log::exception(std::current_exception());
  }
}

}  // namespace

router& router::add_command(std::string name, command_fn f) {
  commands_.insert_or_assign(std::move(name), std::move(f));
  return *this;
}

router& router::add_cancel(std::string name) {
  return add_command(std::move(name), [](context& c) -> task<void> {
    bool had = c.has_chat() && c.has_user() && c.env().db && !(co_await c.state().current()).empty();
    if (had) co_await c.state().clear();
    co_await c.reply(c.plain(c.tr(had ? "cbot.cancelled" : "cbot.nothing_to_cancel")));
  });
}

router& router::add_help(std::string name) {
  const module_rules* mods = modules_;
  auto show = [mods](context& c) -> task<void> {
    auto what = std::string(detail::trim(c.args()));
    if (what.starts_with('/')) what.erase(0, 1);
    void* shard_mods = c.env().modules;
    auto on = [&](const module_rules::entry& e) { return !shard_mods || !mods->enabled || mods->enabled(shard_mods, e.module); };
    if (what.empty()) {
      std::string text = c.tr("cbot.help_title");
      if (mods)
        for (auto& e : mods->commands)
          if (!e.description.empty() && on(e)) text += std::format("\n/{} — {}", e.key, e.description);
      co_await c.reply(c.plain(text));
      co_return;
    }
    if (mods)
      for (auto& e : mods->commands)
        if (e.key == what && on(e)) {
          co_await c.reply(c.plain(c.tr("cbot.usage", what, e.usage) + std::string(e.usage_help)));
          co_return;
        }
    co_await c.reply(c.plain(c.tr("cbot.help_unknown", what)));
  };
  return add_command(std::move(name), show);
}

void router::set_bot_username(std::string username) { username_ = std::move(username); }

bool router::has_command(std::string_view name) const {
  return commands_.contains(std::string(name)) || (modules_ && find_key(modules_->commands, name));
}

task<void> router::publish_commands(tg::api& api, void* shard_modules) {
  tg::set_my_commands p;
  if (modules_)
    for (auto& e : modules_->commands)
      if (!e.description.empty() && (!shard_modules || !modules_->enabled || modules_->enabled(shard_modules, e.module)))
        p.commands.push_back({.command = std::string(e.key), .description = std::string(e.description)});
  co_await api.set_my_commands(std::move(p));
}

task<void> router::dispatch(context& ctx) {
  co_await dispatch(ctx, [this](context& c) { return route(c); });
}

task<void> router::dispatch(context& ctx, std::move_only_function<task<void>(context&)> last) {
  std::exception_ptr failure;
  try {
    next::chain ch;
    if (modules_) {
      ch.module_mw = modules_->middleware;
      ch.mods = ctx.env().modules;
      ch.enabled = modules_->enabled;
    }
    ch.last = [&last, &ctx] { return last(ctx); };
    ch.c = &ctx;
    co_await next::run(ch, 0);
  } catch (...) {
    failure = std::current_exception();
  }
  if (failure) co_await report(ctx, failure);
  if (ctx.callback() && !ctx.answered()) {
    try {
      co_await ctx.answer();  // no handler answered: stop the button's spinner anyway
    } catch (...) {
      log::exception(std::current_exception());
    }
  }
}

task<void> router::route(context& ctx) {
  detail::context_access::parse_command(ctx, username_);
  const mentry* typed_mhit = nullptr;  // a typed button rule that waits for the catch-all rules (see below)
  const mentry* mhit = nullptr;
  void* mods = ctx.env().modules;
  const module_rules* mr = mods && modules_ ? modules_ : nullptr;
  // Whether a module entry takes this update: 1 yes, 0 no, -1 its async guard must say (no coroutine
  // frame per rule on the common, synchronous path).
  auto takes = [&](const mentry& e) -> int {
    if (mr->enabled && !mr->enabled(mods, e.module)) return 0;
    if (e.match && !e.match(ctx)) return 0;
    if (e.sync_check) return e.sync_check(mods, ctx) ? 1 : 0;
    return e.check ? -1 : 1;
  };
  // the cancel command wins over state rules: it must be able to leave any state
  bool cancel = !ctx.command().empty() && ctx.command() == ctx.env().cancel_command;
  if (mr && !cancel && !mr->states.empty() && ctx.has_chat() && ctx.has_user() && ctx.env().db) {
    auto state = co_await ctx.state().current();
    if (!state.empty())
      if (auto* e = find_key(mr->states, state)) {
        int t = takes(*e);
        if (t < 0) t = co_await e->check(mods, ctx);
        if (t) mhit = e;
      }
  }
  if (!mhit && !ctx.command().empty()) {
    if (mr)
      if (auto* e = find_key(mr->commands, ctx.command())) {
        int t = takes(*e);
        if (t < 0) t = co_await e->check(mods, ctx);
        if (t) mhit = e;
      }
    if (!mhit)
      if (auto c = commands_.find(std::string(ctx.command())); c != commands_.end()) {
        detail::context_access::set_handler(ctx, c->first);
        co_await c->second(ctx);
        co_return;
      }
  }
  if (!mhit && mr && !mr->buttons.empty() && ctx.callback() && ctx.callback()->data) {
    auto tag = peek_tag(*ctx.callback()->data);  // one lookup by type id; raw strings fall through
    std::uint16_t id = tag ? tag->id : 0;
    if (tag && id == 0 && ctx.env().data) {  // data stored on the server (spec D.5)
      if (auto key = stored_button_key(*ctx.callback()->data)) {
        auto record = co_await ctx.env().data->buttons->get(*key);
        if (!record) {  // expired
          co_await ctx.answer(ctx.tr("cbot.button_stale"));
          co_return;
        }
        id = stored_record_id(*record).value_or(0);
        ctx.set(detail::stored_record{std::move(*record)});
      }
    }
    if (id != 0)
      if (auto* e = find_button(mr->buttons, id)) {
        int t = takes(*e);
        if (t < 0) t = co_await e->check(mods, ctx);
        // The type's id but another schema check: an old button of the type, or raw data whose
        // number happens to carry that id (any UTF-8 is some number; spec D.7). A rule for raw data
        // that takes it wins; otherwise the typed handler answers "out of date".
        if (t) (e->button_check == tag->check ? mhit : typed_mhit) = e;
      }
  }
  if (!mhit && mr)
    for (auto& e : mr->others) {
      int t = takes(e);
      if (t < 0) t = co_await e.check(mods, ctx);
      if (t) {
        mhit = &e;
        break;
      }
    }
  if (!mhit) mhit = typed_mhit;
  if (mhit) {
    detail::context_access::set_handler(ctx, mhit->what);
    co_await mhit->call(mods, ctx);
  }
}

task<void> router::report_failure(context& ctx, std::exception_ptr e) {
  if (module_error(ctx)) {
    co_await report(ctx, e);
    co_return;
  }
  log::exception(e);
  if (ctx.has_chat()) co_await ctx.reply(ctx.plain(ctx.tr("cbot.failed")));
}

task<void> router::report_interrupted(context& ctx, interrupted_dialog d) {
  if (!modules_) co_return;
  void* mods = ctx.env().modules;
  if (!mods) co_return;
  auto on = [&](const module_rules::interrupted_entry& e) { return !modules_->enabled || modules_->enabled(mods, e.module); };
  for (auto& e : modules_->interrupted)
    if (!e.dialog.empty() && e.dialog == d.name && on(e)) {
      co_await logged([&] { return e.call(mods, ctx, d); });
      co_return;
    }
  bool handled = false;
  for (auto& e : modules_->interrupted)
    if (e.dialog.empty() && on(e)) {
      handled = true;
      co_await logged([&] { return e.call(mods, ctx, d); });
    }
  if (!handled && !modules_->interrupted.empty())  // the author reports dialogs, but this one's name matches none: renamed since?
    log::info("dialog \"{}\" of chat {} was cut off by a restart; no on_dialog_interrupted takes it", d.name, d.chat);
}

task<void> router::report(context& ctx, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const dialog_cancelled&) {
    co_return;  // a dialog that ended without an answer is not a failure
  } catch (...) {
  }
  if (!module_error(ctx)) {
    log::exception(e);
    co_return;
  }
  std::exception_ptr secondary;
  try {
    co_await modules_->error(ctx.env().modules, ctx, e);  // a module's on::error(cbot::everywhere)
  } catch (...) {
    secondary = std::current_exception();  // the error handler itself failed
  }
  if (secondary) log::exception(secondary);
}

}  // namespace cbot::detail
