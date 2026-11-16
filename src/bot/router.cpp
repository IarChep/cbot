module cbot.bot.router;
import std;
import cbot.error;
import cbot.log;
import cbot.net;
import cbot.storage;
import cbot.tg.api;
import cbot.bot.context;

namespace cbot::bot {

namespace {

bool iequals(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); });
}

struct bot_command {
  std::string command;
  std::string description;
};
struct set_my_commands_params {
  std::vector<bot_command> commands;
};

void log_failure(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception& x) {
    log::exception(x);
  } catch (...) {
    log::error("non-standard exception");
  }
}

}  // namespace

std::string describe(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception& x) {
    return x.what();
  } catch (...) {
    return "unknown exception";
  }
}

router& router::command(command_name name, std::string description, handler h) {
  descriptions_.emplace_back(std::string(name.value), std::move(description));
  return command(name, std::move(h));
}

router& router::on_error(error_handler h) {
  on_error_ = std::move(h);
  return *this;
}

net::task<void> router::publish_commands(tg::api& api) {
  set_my_commands_params p;
  for (auto& [name, desc] : descriptions_) p.commands.push_back({name, desc});
  co_await api.call<bool>("setMyCommands", p);
}

net::task<void> router::report(context& ctx, std::exception_ptr e) {
  if (!on_error_) {
    log_failure(e);
    co_return;
  }
  std::exception_ptr secondary;
  try {
    co_await on_error_(ctx, e);
  } catch (...) {
    secondary = std::current_exception();  // the error handler itself failed
  }
  if (secondary) log_failure(secondary);
}

std::optional<media_kind> kind_of(const tg::message& m) {
  if (m.photo) return media_kind::photo;
  if (m.video) return media_kind::video;
  if (m.animation) return media_kind::animation;
  if (m.audio) return media_kind::audio;
  if (m.document) return media_kind::document;
  if (m.voice) return media_kind::voice;
  if (m.video_note) return media_kind::video_note;
  if (m.sticker) return media_kind::sticker;
  return std::nullopt;
}

router& router::command(command_name name, handler h) {
  rules_.push_back({[this, cmd = std::string(name.value)](context& c) {
                      auto* m = c.msg();
                      if (c.callback() || !m || !m->text || !m->text->starts_with('/')) return false;
                      std::string_view t = *m->text;
                      auto head = t.substr(1, t.find(' ') == std::string_view::npos ? t.npos : t.find(' ') - 1);
                      std::string_view name = head, mention;
                      if (auto at = head.find('@'); at != std::string_view::npos) {
                        name = head.substr(0, at);
                        mention = head.substr(at + 1);
                      }
                      if (name != cmd) return false;
                      if (!mention.empty() && !username_.empty() && !iequals(mention, username_)) return false;
                      auto rest = t.substr(std::min(t.size(), head.size() + 1));
                      rest.remove_prefix(std::min(rest.find_first_not_of(' '), rest.size()));
                      c.set_args(std::string(rest));
                      return true;
                    },
                    std::move(h)});
  return *this;
}

router& router::on_media(handler h) {
  return when([](const context& c) { return !c.callback() && c.msg() && kind_of(*c.msg()).has_value(); },
              std::move(h));
}

router& router::on_text(handler h) {
  return when([](const context& c) { return !c.callback() && c.msg() && c.msg()->text.has_value(); }, std::move(h));
}

router& router::on_callback(handler h) {
  return when([](const context& c) { return c.callback() != nullptr; }, std::move(h));
}

router& router::when(filter f, handler h) {
  rules_.push_back({[f = std::move(f)](context& c) mutable { return f(c); }, std::move(h)});
  return *this;
}

void router::set_bot_username(std::string username) { username_ = std::move(username); }

router& router::use(middleware m) {
  middleware_.push_back(std::move(m));
  return *this;
}

net::task<void> next::operator()() const {
  auto& r = *r_;
  auto& c = *c_;
  auto i = i_;
  if (i < r.middleware_.size())
    co_await r.middleware_[i](c, next(r, c, i + 1));
  else
    co_await r.route(c);
}

net::task<void> router::dispatch(context& ctx) {
  std::exception_ptr failure;
  try {
    co_await next(*this, ctx, 0)();
  } catch (...) {
    failure = std::current_exception();  // from middleware; handler errors are reported in route()
  }
  if (failure) co_await report(ctx, failure);
  if (ctx.callback() && !ctx.answered()) {
    try {
      co_await ctx.answer();  // no handler answered: stop the button's spinner anyway
    } catch (const std::exception& e) {
      log::exception(e);
    }
  }
}

net::task<void> router::route(context& ctx) {
  // the current state is loaded once, and only when some rule depends on it
  if (has_state_rules_ && ctx.has_kv() && ctx.chat_id()) co_await ctx.state().current();
  for (auto& r : rules_) {
    if (!r.state.empty() && ctx.state_cache != r.state) continue;
    if (!r.match(ctx)) continue;
    std::exception_ptr failure;
    try {
      co_await r.h(ctx);
    } catch (...) {
      failure = std::current_exception();
    }
    if (failure) co_await report(ctx, failure);
    co_return;
  }
}

}  // namespace cbot::bot
