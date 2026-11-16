// PTB/aiogram-style conveniences: job queue, filter combinators, deep links, antiflood, i18n.
export module cbot.bot.tools;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

export namespace cbot::bot {

// ---------------------------------------------------------------- jobs

// Next `time_of_day` (UTC) strictly after `now`.
std::chrono::sys_seconds next_daily(std::chrono::sys_seconds now, std::chrono::seconds time_of_day);

// Scheduled work on the event loop (reminders, mailings, cleanups). A job that throws is logged;
// repeating jobs keep their schedule.
class jobs {
 public:
  using job = std::move_only_function<net::task<void>()>;
  using id = std::uint64_t;

  id run_once(std::chrono::milliseconds delay, job j);
  id run_repeating(std::chrono::milliseconds interval, job j, std::optional<std::chrono::milliseconds> first = {});
  // shortcut: UTC only; add a time zone parameter if local times are needed
  id run_daily(std::chrono::seconds utc_time_of_day, job j);
  bool cancel(id job_id);  // false if unknown or already finished

  struct state {
    job fn;
    bool cancelled = false;
    bool done = false;
  };

 private:
  id add(std::shared_ptr<state> s);
  std::unordered_map<id, std::shared_ptr<state>> jobs_;
  id next_id_ = 1;
};

// ---------------------------------------------------------------- filters

// Composable update predicate: F::text_starts_with("!") && F::private_chat() || !F::from(42).
class predicate {
 public:
  explicit predicate(std::function<bool(const context&)> f) : f_(std::move(f)) {}
  bool operator()(const context& c) const { return f_(c); }

  friend predicate operator&&(predicate a, predicate b) {
    return predicate([a = std::move(a), b = std::move(b)](const context& c) { return a(c) && b(c); });
  }
  friend predicate operator||(predicate a, predicate b) {
    return predicate([a = std::move(a), b = std::move(b)](const context& c) { return a(c) || b(c); });
  }
  friend predicate operator!(predicate a) {
    return predicate([a = std::move(a)](const context& c) { return !a(c); });
  }

 private:
  std::function<bool(const context&)> f_;
};

struct F {
  static predicate text();                             // has text (or a caption)
  static predicate text_is(std::string s);
  static predicate text_starts_with(std::string prefix);
  static predicate text_contains(std::string part);
  static predicate regex(std::string pattern);         // ECMAScript, searched in the text
  static predicate private_chat();
  static predicate group_chat();                       // group or supergroup
  static predicate channel();
  static predicate media(media_kind kind);
  static predicate from(std::int64_t user_id);
  static predicate chat(std::int64_t chat_id);
  static predicate reply();                            // message replies to another one
  static predicate callback_data_starts_with(std::string prefix);
};

// ---------------------------------------------------------------- deep links

// https://t.me/<bot>?start=<payload>; the payload (1..64 of A-Z a-z 0-9 _ -) arrives as
// c.args() of the /start command.
std::string deep_link(std::string_view bot_username, std::string_view payload);

// ---------------------------------------------------------------- antiflood

// Per-user token bucket: `burst` updates at once, refilled at `per_second`. Excess updates are
// dropped (after `on_drop`, if given). Updates without a user pass through.
middleware antiflood(double per_second, int burst, std::move_only_function<net::task<void>(context&)> on_drop = {});

// ---------------------------------------------------------------- i18n

// Texts per language with std::format placeholders: tr(c, "hello", name). Language = the user's
// language_code without region ("ru-RU" -> "ru"); falls back to the default language, then to the key.
class i18n {
 public:
  explicit i18n(std::string default_lang = "en") : default_(std::move(default_lang)) {}

  i18n& add(std::string lang, std::string key, std::string text);
  i18n& load_json(std::string lang, std::string_view json_object);  // {"key": "text", ...}
  i18n& load_dir(const std::filesystem::path& dir);                  // <lang>.json files

  std::string get(std::string_view lang, std::string_view key) const;
  std::string lang_of(const context& c) const;

  template <class... A>
  std::string operator()(const context& c, std::string_view key, A&&... args) const {
    auto text = get(lang_of(c), key);
    if constexpr (sizeof...(A) == 0) {
      return text;
    } else {
      try {
        return std::vformat(text, std::make_format_args(args...));
      } catch (const std::format_error&) {
        return text;  // a broken translation must not break the handler
      }
    }
  }

 private:
  std::string default_;
  std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>> texts_;
};

}  // namespace cbot::bot
