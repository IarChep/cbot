// Filters for router rules (F::text(), F::from(id), ...) and deep links.
export module cbot.bot.filters;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

export namespace cbot {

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


// https://t.me/<bot>?start=<payload>; the payload (1..64 of A-Z a-z 0-9 _ -) arrives as
// c.args() of the /start command.
std::string deep_link(std::string_view bot_username, std::string_view payload);

}  // namespace cbot
