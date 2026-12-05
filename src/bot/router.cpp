module cbot.bot.router;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.storage;
import cbot.tg.api;
import cbot.bot.context;

namespace cbot {

// Middleware and filter of one router; included routers point to the router they joined.
struct router::scope {
  std::vector<middleware> mw;
  predicate filter;
  std::shared_ptr<scope> parent;
};

struct router::rule {
  predicate match;
  handler h;
  std::shared_ptr<scope> owner;
  std::string state;  // state rules only
};

std::string describe(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception& x) {
    return x.what();
  } catch (...) {
    return "unknown exception";
  }
}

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

}  // namespace

router::router() : scope_(std::make_shared<scope>()) {}
router::router(router&&) noexcept = default;
router& router::operator=(router&&) noexcept = default;

router::router(const router& o)
    : descriptions_(o.descriptions_),
      usages_(o.usages_),
      state_keys_(o.state_keys_),
      button_ids_(o.button_ids_),
      button_checks_(o.button_checks_),
      on_error_(o.on_error_),
      interrupted_(o.interrupted_),
      dialog_hooks_(o.dialog_hooks_),
      named_dialogs_(o.named_dialogs_),
      modules_(o.modules_),
      username_(o.username_) {
  // scopes form a tree (included routers point to their parent): copy each one once
  std::unordered_map<const scope*, std::shared_ptr<scope>> copies;
  auto copy_scope = [&](this auto& self, const std::shared_ptr<scope>& s) -> std::shared_ptr<scope> {
    if (!s) return nullptr;
    if (auto it = copies.find(s.get()); it != copies.end()) return it->second;
    auto c = std::make_shared<scope>(s->mw, s->filter, nullptr);
    copies.emplace(s.get(), c);
    c->parent = self(s->parent);
    return c;
  };
  auto copy_rules = [&](const std::vector<std::shared_ptr<rule>>& rules) {
    std::vector<std::shared_ptr<rule>> out;
    out.reserve(rules.size());
    for (auto& r : rules) out.push_back(std::make_shared<rule>(r->match, r->h, copy_scope(r->owner), r->state));
    return out;
  };
  scope_ = copy_scope(o.scope_);
  state_rules_ = copy_rules(o.state_rules_);
  others_ = copy_rules(o.others_);
  for (auto& [name, rules] : o.commands_) commands_.emplace(name, copy_rules(rules));
  for (auto& [id, r] : o.buttons_) buttons_.emplace(id, std::make_shared<rule>(r->match, r->h, copy_scope(r->owner), r->state));
}

router& router::operator=(const router& o) {
  if (this != &o) *this = router(o);
  return *this;
}
router::~router() = default;

predicate router::any_media() {
  return predicate([](const context& c) { return c.has_msg() && kind_of(c.msg()).has_value(); });
}

router& router::add(predicate when, handler h) {
  ++generation_;
  others_.push_back(std::make_shared<rule>(std::move(when), std::move(h), scope_));
  return *this;
}

router& router::add_command(std::string name, std::string description, handler h, predicate p) {
  ++generation_;
  if (!description.empty()) descriptions_.emplace_back(name, std::move(description));
  commands_[std::move(name)].push_back(std::make_shared<rule>(std::move(p), std::move(h), scope_));
  return *this;
}

router& router::add_state(std::string key, predicate when, handler h) {
  ++generation_;
  state_rules_.push_back(std::make_shared<rule>(std::move(when), std::move(h), scope_, std::move(key)));
  return *this;
}

void router::set_usage(std::string name, std::pair<std::string, std::string> usage) {
  usages_.insert_or_assign(std::move(name), std::move(usage));
}

router& router::add_help(std::string name) {
  struct command_doc {
    std::string name, description, params, help;
  };
  std::vector<command_doc> docs;  // the bot's own; module commands are read at the call (they may be switched off)
  for (auto& [n, d] : descriptions_) {
    auto u = usages_.find(n);
    docs.push_back({n, d, u == usages_.end() ? "" : u->second.first, u == usages_.end() ? "" : u->second.second});
  }
  std::map<std::string, std::pair<std::string, std::string>> usages = usages_;
  const module_rules* mods = modules_;
  auto show = [docs = std::move(docs), usages = std::move(usages), mods](context& c) -> task<void> {
    auto what = std::string(detail::trim(c.args()));
    if (what.starts_with('/')) what.erase(0, 1);
    void* shard_mods = c.env().modules;
    auto on = [&](const module_rules::entry& e) { return !shard_mods || !mods->enabled || mods->enabled(shard_mods, e.module); };
    if (what.empty()) {
      std::string text = c.tr("cbot.help_title");
      for (auto& d : docs) text += std::format("\n/{} — {}", d.name, d.description);
      if (mods)
        for (auto& e : mods->commands)
          if (!e.description.empty() && on(e)) text += std::format("\n/{} — {}", e.key, e.description);
      co_await c.reply(std::move(text));
      co_return;
    }
    if (mods)
      for (auto& e : mods->commands)
        if (e.key == what && on(e)) {
          co_await c.reply(c.tr("cbot.usage", what, e.usage) + std::string(e.usage_help));
          co_return;
        }
    if (auto u = usages.find(what); u != usages.end()) {
      co_await c.reply(c.tr("cbot.usage", what, u->second.first) + u->second.second);
      co_return;
    }
    co_await c.reply(c.tr("cbot.help_unknown", what));
  };
  return add_command(std::move(name), {}, show, {});
}

void router::add_state_key(std::string key, std::string type) {
  auto [it, fresh] = state_keys_.try_emplace(key, type);
  if (!fresh && it->second != type)
    throw std::logic_error(std::format("two state enums map to the same key \"{}\"", key));
}

void router::add_button_id(std::uint16_t id, std::string type) {
  auto [it, fresh] = button_ids_.try_emplace(id, type);
  if (fresh) return;
  if (it->second == type) throw std::logic_error(std::format("on_callback<{}>: registered twice", type));
  throw std::logic_error(std::format("on_callback: {} and {} have the same button id {} (give one [[=cbot::button_id(n)]])",
                                     it->second, type, id));
}

router& router::add_button(button_tag_t tag, std::string type, predicate when, handler h) {
  add_button_id(tag.id, std::move(type));
  ++generation_;
  button_checks_.emplace(tag.id, tag.check);
  buttons_.emplace(tag.id, std::make_shared<rule>(std::move(when), std::move(h), scope_));
  return *this;
}

router& router::add_middleware(middleware m) {
  ++generation_;
  scope_->mw.push_back(std::move(m));
  return *this;
}

router& router::filter(predicate p) {
  ++generation_;
  scope_->filter = std::move(scope_->filter) && std::move(p);
  return *this;
}

router& router::include(router sub) {
  ++generation_;
  for (auto& [k, v] : sub.state_keys_) add_state_key(k, v);
  for (auto& [k, v] : sub.button_ids_) add_button_id(k, v);
  sub.scope_->parent = scope_;
  std::ranges::move(sub.state_rules_, std::back_inserter(state_rules_));
  std::ranges::move(sub.others_, std::back_inserter(others_));
  for (auto& [name, rules] : sub.commands_) std::ranges::move(rules, std::back_inserter(commands_[name]));
  buttons_.merge(sub.buttons_);
  button_checks_.merge(sub.button_checks_);
  std::ranges::move(sub.descriptions_, std::back_inserter(descriptions_));
  usages_.merge(sub.usages_);
  std::ranges::move(sub.interrupted_, std::back_inserter(interrupted_));
  for (auto& [id, h] : sub.dialog_hooks_) add_dialog_hook(id, sub.named_dialogs_.contains(id), std::move(h));
  return *this;
}

router& router::add_dialog_hook(std::string id, bool named, interrupted_handler h) {
  if (id.empty()) throw std::logic_error("on_dialog_interrupted: an empty dialog name");
  if (dialog_hooks_.contains(id)) throw std::logic_error(std::format("on_dialog_interrupted(\"{}\"): registered twice", id));
  ++generation_;
  if (named) named_dialogs_.insert(id);
  dialog_hooks_.emplace(std::move(id), std::move(h));
  return *this;
}

void router::check_dialog_hooks() const {
  for (auto& [id, h] : dialog_hooks_) {
    bool command = commands_.contains(id);
    if (named_dialogs_.contains(id)) {
      if (command)
        throw std::logic_error(std::format("on_dialog_interrupted(cbot::dialog_name(\"{}\")): \"{}\" is a command, and its dialog is "
                                           "named so already: on_dialog_interrupted(\"{}\", ...)", id, id, id));
      continue;
    }
    if (command) continue;
    bool module_command = modules_ && find_key(modules_->commands, id);
    throw std::logic_error(
        module_command
            ? std::format("on_dialog_interrupted(\"{}\"): the command belongs to a module; mark its handler "
                          "[[=cbot::on_interrupted<&module::method>{{}}]]", id)
            : std::format("on_dialog_interrupted(\"{}\"): the bot has no command \"{}\" (a dialog of another rule: "
                          "on_dialog_interrupted(cbot::dialog_name(\"{}\"), ...) and c.dialog_id(\"{}\") in its handler)",
                          id, id, id, id));
  }
}

router& router::set_error_handler(error_handler h) {
  ++generation_;
  on_error_ = std::move(h);
  return *this;
}

void router::set_bot_username(std::string username) {
  ++generation_;
  username_ = std::move(username);
}

bool router::has_command(std::string_view name) const {
  return commands_.contains(std::string(name)) || (modules_ && find_key(modules_->commands, name));
}

task<void> router::publish_commands(tg::api& api, void* shard_modules) {
  tg::set_my_commands p;
  if (modules_)
    for (auto& e : modules_->commands)
      if (!e.description.empty() && (!shard_modules || !modules_->enabled || modules_->enabled(shard_modules, e.module)))
        p.commands.push_back({.command = std::string(e.key), .description = std::string(e.description)});
  for (auto& [name, desc] : descriptions_) p.commands.push_back({.command = name, .description = desc});
  co_await api.set_my_commands(std::move(p));
}

task<void> next::operator()() const {
  if (*called_) throw std::logic_error("next() called twice");
  *called_ = true;
  co_await run(*ch_, i_);
}

task<void> next::around(context& c, const std::copyable_function<task<void>(context&, next)>& mw,
                        std::move_only_function<task<void>()> last) {
  chain ch;
  auto copy = mw;  // the chain holds non-const pointers
  ch.mw.push_back(&copy);
  ch.last = std::move(last);
  ch.c = &c;
  co_await run(ch, 0);
}

task<void> next::run(chain& ch, std::size_t i) {
  bool called = false;
  if (i < ch.mw.size()) {
    co_await (*ch.mw[i])(*ch.c, next(ch, i + 1, called));
    co_return;
  }
  for (auto j = i - ch.mw.size(); j < ch.module_mw.size(); ++j, ++i) {
    auto& m = ch.module_mw[j];
    if (ch.enabled && !ch.enabled(ch.mods, m.module)) continue;
    co_await m.call(ch.mods, *ch.c, next(ch, i + 1, called));
    co_return;
  }
  co_await ch.last();
}

bool router::matches(const rule& r, const context& c) const {
  for (auto* s = r.owner.get(); s; s = s->parent.get())
    if (!s->filter(c)) return false;
  return r.match(c);
}

task<void> router::dispatch(context& ctx) {
  co_await dispatch(ctx, [this](context& c) { return route(c); });
}

task<void> router::dispatch(context& ctx, std::move_only_function<task<void>(context&)> last) {
  std::exception_ptr failure;
  try {
    next::chain ch;
    for (auto& m : scope_->mw) ch.mw.push_back(&m);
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
  rule* hit = nullptr;
  std::string_view hit_name = "<lambda>";  // a command's name; a key of commands_, stable
  rule* typed_hit = nullptr;  // a typed button rule that waits for the catch-all rules (see below)
  const mentry* typed_mhit = nullptr;
  const mentry* mhit = nullptr;  // a module's rule (spec C.6: at each stage the modules come first)
  void* mods = ctx.env().modules;
  // Whether a module entry takes this update: 1 yes, 0 no, -1 its async guard must say (no coroutine
  // frame per rule on the common, synchronous path).
  auto takes = [&](const mentry& e) -> int {
    if (modules_->enabled && !modules_->enabled(mods, e.module)) return 0;
    if (e.match && !e.match(ctx)) return 0;
    if (e.sync_check) return e.sync_check(mods, ctx) ? 1 : 0;
    return e.check ? -1 : 1;
  };
  // module rules belong to this router: its filter() applies to them as to its own rules
  const module_rules* mr = mods && modules_ && scope_->filter(ctx) ? modules_ : nullptr;
  // the cancel command wins over state rules: it must be able to leave any state
  bool cancel = !ctx.command().empty() && ctx.command() == ctx.env().cancel_command;
  bool module_states = mr && !mr->states.empty();
  if (!cancel && (!state_rules_.empty() || module_states) && ctx.has_chat() && ctx.has_user() && ctx.env().db) {
    auto state = co_await ctx.state().current();
    if (!state.empty()) {
      if (module_states)
        if (auto* e = find_key(mr->states, state)) {
          int t = takes(*e);
          if (t < 0) t = co_await e->check(mods, ctx);
          if (t) mhit = e;
        }
      if (!mhit) {
        auto it = std::ranges::find_if(state_rules_, [&](auto& r) { return r->state == state && matches(*r, ctx); });
        if (it != state_rules_.end()) hit = it->get();
      }
    }
  }
  if (!hit && !mhit && !ctx.command().empty()) {
    if (mr)
      if (auto* e = find_key(mr->commands, ctx.command())) {
        int t = takes(*e);
        if (t < 0) t = co_await e->check(mods, ctx);
        if (t) mhit = e;
      }
    if (!mhit)
      if (auto c = commands_.find(std::string(ctx.command())); c != commands_.end()) {
        auto it = std::ranges::find_if(c->second, [&](auto& r) { return matches(*r, ctx); });
        if (it != c->second.end()) hit = it->get(), hit_name = c->first;
      }
  }
  bool module_buttons = mr && !mr->buttons.empty();
  if (!hit && !mhit && (!buttons_.empty() || module_buttons) && ctx.callback() && ctx.callback()->data) {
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
    bool same_schema = true;
    if (id != 0 && module_buttons)
      if (auto* e = find_button(mr->buttons, id)) {
        int t = takes(*e);
        if (t < 0) t = co_await e->check(mods, ctx);
        if (t) mhit = e, same_schema = e->button_check == tag->check;
      }
    if (id != 0 && !mhit)
      if (auto b = buttons_.find(id); b != buttons_.end() && matches(*b->second, ctx))
        hit = b->second.get(), same_schema = button_checks_.at(id) == tag->check;
    // The type's id but another schema check: an old button of the type, or raw data whose number
    // happens to carry that id (any UTF-8 is some number; spec D.7). A rule for raw data that takes
    // it wins; otherwise the typed handler answers "out of date".
    if (!same_schema) {
      typed_hit = std::exchange(hit, nullptr);
      typed_mhit = std::exchange(mhit, nullptr);
    }
  }
  if (!hit && !mhit && mr)
    for (auto& e : mr->others) {
      int t = takes(e);
      if (t < 0) t = co_await e.check(mods, ctx);
      if (t) {
        mhit = &e;
        break;
      }
    }
  if (!hit && !mhit) {
    auto it = std::ranges::find_if(others_, [&](auto& r) { return matches(*r, ctx); });
    if (it != others_.end()) hit = it->get();
  }
  if (!hit && !mhit) hit = typed_hit, mhit = typed_mhit;
  if (mhit) {
    detail::context_access::set_handler(ctx, mhit->what, &named_dialogs_);
    co_await mhit->call(mods, ctx);
  } else if (hit) {
    detail::context_access::set_handler(ctx, hit_name, &named_dialogs_);
    co_await run_rule(*hit, ctx);
  }
}

void router::check_module_clashes() const {
  if (!modules_) return;
  auto clash = [](std::string_view what, std::string_view key, std::string_view module) {
    throw std::logic_error(std::format("{} '{}' is handled both by module rule {} and by a rule of the bot (b.{}...)", what,
                                       key, module, what == "command" ? "command" : what == "button" ? "on_callback" : "on_state"));
  };
  for (auto& e : modules_->commands)
    if (commands_.contains(std::string(e.key))) clash("command", e.key, e.what);
  for (auto& e : modules_->buttons)
    if (auto it = button_ids_.find(e.button); it != button_ids_.end()) clash("button", it->second, e.what);
  for (auto& e : modules_->states)
    if (std::ranges::any_of(state_rules_, [&](auto& r) { return r->state == e.key; })) clash("state", e.key, e.what);
}

task<void> router::run_rule(rule& r, context& ctx) {
  // middleware of the included routers between the root and the rule, outermost first
  std::vector<scope*> scopes;
  for (auto* s = r.owner.get(); s && s != scope_.get(); s = s->parent.get()) scopes.push_back(s);
  next::chain ch;
  for (auto* s : scopes | std::views::reverse)
    for (auto& m : s->mw) ch.mw.push_back(&m);
  ch.last = [&r, &ctx] { return r.h(ctx); };
  ch.c = &ctx;
  co_await next::run(ch, 0);
}

task<void> router::report_failure(context& ctx, std::exception_ptr e) {
  if (on_error_ || module_error(ctx)) {
    co_await report(ctx, e);
    co_return;
  }
  log::exception(e);
  if (ctx.has_chat()) co_await ctx.reply(ctx.tr("cbot.failed"));
}

namespace {
template <class F>
task<void> logged(F f) {
  try {
    co_await f();
  } catch (...) {
    log::exception(std::current_exception());
  }
}
}  // namespace

task<void> router::report_interrupted(context& ctx, interrupted_dialog d) {
  void* mods = ctx.env().modules;
  auto on = [&](const module_rules::interrupted_entry& e) { return !modules_->enabled || modules_->enabled(mods, e.module); };
  if (auto own = dialog_hooks_.find(d.name); own != dialog_hooks_.end()) {
    co_await logged([&] { return own->second(d, ctx); });
    co_return;
  }
  if (modules_ && mods)
    for (auto& e : modules_->interrupted)
      if (!e.dialog.empty() && e.dialog == d.name && on(e)) {
        co_await logged([&] { return e.call(mods, ctx, d); });
        co_return;
      }
  bool handled = false;
  for (auto& h : interrupted_) {
    handled = true;
    co_await logged([&] { return h(d, ctx); });
  }
  if (modules_ && mods)
    for (auto& e : modules_->interrupted)
      if (e.dialog.empty() && on(e)) {
        handled = true;
        co_await logged([&] { return e.call(mods, ctx, d); });
      }
  bool any = !dialog_hooks_.empty() || (modules_ && !modules_->interrupted.empty());
  if (!handled && any)  // the author reports dialogs, but this one's name matches none: renamed since?
    log::info("dialog \"{}\" of chat {} was cut off by a restart; no on_dialog_interrupted takes it", d.name, d.chat);
}

task<void> router::report(context& ctx, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const dialog_cancelled&) {
    co_return;  // a dialog that ended without an answer is not a failure
  } catch (...) {
  }
  if (module_error(ctx)) {  // a module's on::error(cbot::everywhere)
    std::exception_ptr secondary;
    try {
      co_await modules_->error(ctx.env().modules, ctx, e);
    } catch (...) {
      secondary = std::current_exception();  // the error handler itself failed
    }
    if (secondary) log::exception(secondary);
    co_return;
  }
  if (!on_error_) {
    log::exception(e);
    co_return;
  }
  std::exception_ptr secondary;
  try {
    co_await on_error_(ctx, e);
  } catch (...) {
    secondary = std::current_exception();  // the error handler itself failed
  }
  if (secondary) log::exception(secondary);
}

}  // namespace cbot
