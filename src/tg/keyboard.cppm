export module cbot.tg.api:keyboard;
import std;
import cbot.json;
import cbot.tg.types;
import cbot.button;

export namespace cbot::tg {

// Fluent inline-keyboard builder; chains on temporaries too:
//   keyboard{}.button("Yes", "yes").button("-1", vote{-1}).row().url("Docs", "https://...")
class keyboard {
 public:
  keyboard& row() {
    rows_.emplace_back();
    return *this;
  }
  // callback_data: 1..64 bytes (Bot API limit); a literal of the wrong size is a programming error
  keyboard& button(std::string text, std::string callback_data)
    pre(!callback_data.empty() && callback_data.size() <= 64) {
    current().push_back({.text = std::move(text), .callback_data = std::move(callback_data)});
    return *this;
  }
  // Typed data (spec part D: packed to the limit of 64 bytes), routed back with
  // router::on_callback<T>. Data that does not fit: std::length_error (it depends on run-time values).
  template <class T>
    requires(!std::convertible_to<const T&, std::string> && cbot::button_data<T>)
  keyboard& button(std::string text, const T& data) {
    return button(std::move(text), cbot::encode_button(data));
  }
  keyboard& url(std::string text, std::string url) {
    current().push_back({.text = std::move(text), .url = std::move(url)});
    return *this;
  }

  inline_keyboard_markup build() const {
    inline_keyboard_markup m;
    for (auto& r : rows_)
      if (!r.empty()) m.inline_keyboard.push_back(r);
    return m;
  }
  operator inline_keyboard_markup() const { return build(); }

 private:
  std::vector<inline_keyboard_button>& current() {
    if (rows_.empty()) rows_.emplace_back();
    return rows_.back();
  }
  std::vector<std::vector<inline_keyboard_button>> rows_;
};

// Keyboard that replaces the user's letter keyboard; pressing a button sends its text:
//   reply_keyboard{}.button("Yes").button("No").row().contact("My number").resize().one_time()
class reply_keyboard {
 public:
  reply_keyboard& button(std::string text) { return add({.text = std::move(text)}); }
  reply_keyboard& contact(std::string text) { return add({.text = std::move(text), .request_contact = true}); }
  reply_keyboard& location(std::string text) { return add({.text = std::move(text), .request_location = true}); }
  reply_keyboard& row() {
    m_.keyboard.emplace_back();
    return *this;
  }
  reply_keyboard& resize() {
    m_.resize_keyboard = true;
    return *this;
  }
  reply_keyboard& one_time() {
    m_.one_time_keyboard = true;
    return *this;
  }
  reply_keyboard& placeholder(std::string text) {
    m_.input_field_placeholder = std::move(text);
    return *this;
  }

  reply_keyboard_markup build() const {
    auto m = m_;
    std::erase_if(m.keyboard, [](auto& r) { return r.empty(); });
    return m;
  }
  operator reply_keyboard_markup() const { return build(); }

 private:
  reply_keyboard& add(keyboard_button b) {
    if (m_.keyboard.empty()) m_.keyboard.emplace_back();
    m_.keyboard.back().push_back(std::move(b));
    return *this;
  }
  reply_keyboard_markup m_;
};

// Hides a reply_keyboard.
inline reply_keyboard_remove remove_keyboard() { return {.remove_keyboard = true}; }

}  // namespace cbot::tg
