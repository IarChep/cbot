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

}  // namespace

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
  try {
    co_await next(*this, ctx, 0)();
  } catch (const std::exception& e) {
    log::exception(e);  // from middleware; handler errors are caught in route()
  }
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
    try {
      co_await r.h(ctx);
    } catch (const std::exception& e) {
      log::exception(e);
    }
    co_return;
  }
}

}  // namespace cbot::bot
