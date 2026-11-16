export module cbot.bot.router;
import std;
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

// Rules are tried in registration order; the first match handles the update. A handler that
// throws is logged and does not affect other updates.
class router {
 public:
  router& command(command_name name, handler h);
  template <media_kind K>
  router& on(handler h) {
    return when([](const context& c) { return c.msg() && kind_of(*c.msg()) == K; }, std::move(h));
  }
  router& on_media(handler h);
  router& on_text(handler h);
  router& on_callback(handler h);
  router& when(filter f, handler h);

  // Commands addressed to another bot ("/cmd@other_bot") are not matched.
  void set_bot_username(std::string username);

  net::task<void> dispatch(context& ctx);

 private:
  struct rule {
    std::move_only_function<bool(context&)> match;
    handler h;
  };
  std::vector<rule> rules_;
  std::string username_;
};

}  // namespace cbot::bot
