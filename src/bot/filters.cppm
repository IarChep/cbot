// Filters for router rules (F::text(), F::from(id), ...) and deep links.
export module cbot.bot.filters;
import std;
import cbot.tg.api;
import cbot.bot.context;

export namespace cbot {

enum class media_kind { photo, video, animation, audio, document, voice, video_note, sticker };

// Which media the message carries (animations also carry `document`; animation wins).
std::optional<media_kind> kind_of(const tg::message& m);

// The one filter type of the router: F::text_starts_with("!") && F::private_chat() || !F::from(42).
// Default-constructed = always true.
class predicate {
 public:
  predicate() = default;
  inline explicit predicate(std::function<bool(const context&)> f) : f_(std::move(f)) {}
  inline bool operator()(const context& c) const { return !f_ || f_(c); }
  inline bool always() const noexcept { return !f_; }

  friend predicate operator&&(predicate a, predicate b) {
    if (a.always()) return b;
    if (b.always()) return a;
    return predicate([a = std::move(a), b = std::move(b)](const context& c) { return a(c) && b(c); });
  }
  friend predicate operator||(predicate a, predicate b) {
    if (a.always() || b.always()) return {};
    return predicate([a = std::move(a), b = std::move(b)](const context& c) { return a(c) || b(c); });
  }
  friend predicate operator!(predicate a) {
    return predicate([a = std::move(a)](const context& c) { return !a(c); });
  }

 private:
  std::function<bool(const context&)> f_;
};

struct F {
  static predicate new_message();                      // update.message (not edited, not a channel post)
  static predicate text();                             // the message has text (not a caption)
  static predicate caption();
  static predicate text_is(std::string s);             // c.text(): text, else caption
  static predicate text_starts_with(std::string prefix);
  static predicate text_contains(std::string part);
  static predicate regex(std::string pattern);         // ECMAScript, searched in c.text()
  static predicate private_chat();
  static predicate group_chat();                       // group or supergroup
  static predicate channel();
  static predicate media(media_kind kind);
  static predicate from(std::int64_t user_id);
  static predicate chat(std::int64_t chat_id);
  static predicate reply();                            // the message replies to another one
  static predicate callback();                         // a button press
  static predicate callback_data_starts_with(std::string prefix);
  // Any update kind: F::update(&tg::update::my_chat_member).
  template <class M>
  inline static predicate update(cbot::boxed<M> tg::update::* field) {
    return predicate([field](const context& c) { return (c.update().*field).has_value(); });
  }
};

// https://t.me/<bot>?start=<payload>; the payload (1..64 of A-Z a-z 0-9 _ -) arrives as
// c.args() of the /start command.
std::string deep_link(std::string_view bot_username, std::string_view payload);

}  // namespace cbot
