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

router::router() : scope_(std::make_shared<scope>()) {}
router::router(router&&) noexcept = default;
router& router::operator=(router&&) noexcept = default;

router::router(const router& o)
    : descriptions_(o.descriptions_),
      state_keys_(o.state_keys_),
      button_ids_(o.button_ids_),
      on_error_(o.on_error_),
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

router& router::add_button(std::uint16_t id, std::string type, predicate when, handler h) {
  add_button_id(id, std::move(type));
  ++generation_;
  buttons_.emplace(id, std::make_shared<rule>(std::move(when), std::move(h), scope_));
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
  std::ranges::move(sub.descriptions_, std::back_inserter(descriptions_));
  return *this;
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

bool router::has_command(std::string_view name) const { return commands_.contains(std::string(name)); }

task<void> router::publish_commands(tg::api& api) {
  tg::set_my_commands p;
  for (auto& [name, desc] : descriptions_) p.commands.push_back({.command = name, .description = desc});
  co_await api.set_my_commands(std::move(p));
}

task<void> next::operator()() const {
  if (*called_) throw std::logic_error("next() called twice");
  *called_ = true;
  co_await run(*ch_, i_);
}

task<void> next::run(chain& ch, std::size_t i) {
  if (i == ch.mw.size()) {
    co_await ch.last();
    co_return;
  }
  bool called = false;
  co_await (*ch.mw[i])(*ch.c, next(ch, i + 1, called));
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
  // the cancel command wins over state rules: it must be able to leave any state
  bool cancel = !ctx.command().empty() && ctx.command() == ctx.env().cancel_command;
  if (!cancel && !state_rules_.empty() && ctx.has_chat() && ctx.has_user() && ctx.env().db) {
    auto state = co_await ctx.state().current();
    if (!state.empty()) {
      auto it = std::ranges::find_if(state_rules_, [&](auto& r) { return r->state == state && matches(*r, ctx); });
      if (it != state_rules_.end()) hit = it->get();
    }
  }
  if (!hit && !ctx.command().empty()) {
    if (auto c = commands_.find(std::string(ctx.command())); c != commands_.end()) {
      auto it = std::ranges::find_if(c->second, [&](auto& r) { return matches(*r, ctx); });
      if (it != c->second.end()) hit = it->get();
    }
  }
  if (!hit && !buttons_.empty() && ctx.callback() && ctx.callback()->data) {
    auto tag = peek_tag(*ctx.callback()->data);  // one lookup by type id; raw strings fall through
    std::uint16_t id = tag ? tag->id : 0;
    if (tag && id == 0 && ctx.env().db) {  // data stored on the server (spec D.5)
      if (auto key = stored_button_key(*ctx.callback()->data)) {
        auto record = co_await ctx.db().get<std::string>(*key);
        if (!record) {  // expired
          co_await ctx.answer(ctx.tr("cbot.button_stale"));
          co_return;
        }
        id = stored_record_id(*record).value_or(0);
        ctx.set(detail::stored_record{std::move(*record)});
      }
    }
    if (id != 0)
      if (auto b = buttons_.find(id); b != buttons_.end() && matches(*b->second, ctx)) hit = b->second.get();
  }
  if (!hit) {
    auto it = std::ranges::find_if(others_, [&](auto& r) { return matches(*r, ctx); });
    if (it != others_.end()) hit = it->get();
  }
  if (hit) co_await run_rule(*hit, ctx);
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

task<void> router::report(context& ctx, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const dialog_cancelled&) {
    co_return;  // a dialog that ended without an answer is not a failure
  } catch (...) {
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
