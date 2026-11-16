export module cbot.bot.router;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.tg.api;
export import cbot.bot.context;

export namespace cbot::bot {

// Command names are checked at compile time: 1..32 chars of [a-z0-9_].
struct command_name {
  std::string_view value;
  template <std::size_t N>
  consteval command_name(const char (&s)[N]) : value(s, N - 1) {
    if (value.empty() || value.size() > 32) throw "command name must be 1..32 characters";
    for (char c : value)
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
        throw "command name may only contain a-z, 0-9 and _";
  }
};

enum class media_kind { photo, video, animation, audio, document, voice, video_note, sticker };

// Which media the message carries (animations also carry `document`; animation wins).
std::optional<media_kind> kind_of(const tg::message& m);

using handler = std::move_only_function<net::task<void>(context&)>;
using filter = std::move_only_function<bool(const context&)>;

class router;

// Continues the middleware chain (and finally the routing). Call it at most once.
class next {
 public:
  net::task<void> operator()() const;

 private:
  friend class router;
  next(router& r, context& c, std::size_t i) : r_(&r), c_(&c), i_(i) {}
  router* r_;
  context* c_;
  std::size_t i_;
};

// Runs around every update, in registration order: code before `co_await n()` runs on the way in,
// after it on the way out; not calling n() stops the update.
using middleware = std::move_only_function<net::task<void>(context&, next)>;

// Called when a handler or middleware throws (instead of just logging it).
using error_handler = std::move_only_function<net::task<void>(context&, std::exception_ptr)>;

// "what()" of an exception_ptr, for error handlers.
std::string describe(std::exception_ptr e);

// Rules are tried in registration order; the first match handles the update. Handlers that throw
// are logged and do not affect other updates. Rules without a state match in any state (as in
// aiogram), so register state handlers before catch-alls like on_text.
class router {
 public:
  router& use(middleware m);

  router& command(command_name name, handler h);
  // Same, listed in the Telegram command menu by publish_commands().
  router& command(command_name name, std::string description, handler h);
  template <media_kind K>
  router& on(handler h) {
    return when([](const context& c) { return !c.callback() && c.msg() && kind_of(*c.msg()) == K; }, std::move(h));
  }
  router& on_media(handler h);
  router& on_text(handler h);
  router& on_callback(handler h);
  // Typed button data (see tg::keyboard::button(text, T)): f(context&, T) -> task<void>.
  template <class T, class F>
  router& on_callback(F f);
  // Messages from a chat+user currently in `state` (see context::state()).
  template <class E>
    requires std::is_enum_v<E>
  router& on_state(E state, handler h);
  router& when(filter f, handler h);

  router& on_error(error_handler h);

  // Commands addressed to another bot ("/cmd@other_bot") are not matched.
  void set_bot_username(std::string username);

  // setMyCommands with every command registered with a description.
  net::task<void> publish_commands(tg::api& api);

  net::task<void> dispatch(context& ctx);

 private:
  friend class next;
  net::task<void> report(context& ctx, std::exception_ptr e);
  error_handler on_error_;
  std::vector<std::pair<std::string, std::string>> descriptions_;
  struct rule {
    std::move_only_function<bool(context&)> match;
    handler h;
    std::string state;  // empty = any state
  };
  net::task<void> route(context& ctx);

  std::vector<middleware> middleware_;
  std::vector<rule> rules_;
  std::string username_;
  bool has_state_rules_ = false;
};

template <class T, class F>
router& router::on_callback(F f) {
  return when(
      [](const context& c) { return c.callback() && tg::decode_callback<T>(c.callback()->data.value_or("")); },
      [f = std::move(f)](context& c) mutable -> net::task<void> {
        auto data = tg::decode_callback<T>(c.callback()->data.value_or(""));
        co_await f(c, std::move(*data));
      });
}

template <class E>
  requires std::is_enum_v<E>
router& router::on_state(E state, handler h) {
  has_state_rules_ = true;
  rules_.push_back({[](context& c) { return !c.callback() && c.msg() != nullptr; }, std::move(h), json::enum_key(state)});
  return *this;
}

}  // namespace cbot::bot
