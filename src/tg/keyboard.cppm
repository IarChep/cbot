export module cbot.tg.api:keyboard;
import std;
import cbot.json;
import cbot.tg.types;

export namespace cbot::tg {

// Typed callback data: any reflectable struct becomes "<type>:<json>", e.g. vote{-1} -> vote:{"delta":-1}.
// Define `static constexpr std::string_view callback_prefix = "v";` in the struct to save bytes
// (Telegram allows 64 bytes of callback_data).
template <class T>
consteval std::string_view callback_prefix_of() {
  if constexpr (requires { T::callback_prefix; })
    return T::callback_prefix;
  else
    return json::type_name<T>();
}

template <class T>
std::string encode_callback(const T& data) {
  return std::format("{}:{}", callback_prefix_of<T>(), json::serialize(data));
}

template <class T>
std::optional<T> decode_callback(std::string_view raw) {
  constexpr auto prefix = callback_prefix_of<T>();
  if (raw.size() <= prefix.size() || !raw.starts_with(prefix) || raw[prefix.size()] != ':') return std::nullopt;
  auto v = json::parse<T>(raw.substr(prefix.size() + 1));
  return v ? std::optional<T>(std::move(*v)) : std::nullopt;
}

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
  // Typed data, routed back with router::on_callback<T>.
  template <class T>
    requires(!std::convertible_to<const T&, std::string> && json::serializable<T>)
  keyboard& button(std::string text, const T& data) {
    auto encoded = encode_callback(data);  // its size depends on run-time values: an exception, not a contract
    if (encoded.size() > 64)
      throw std::invalid_argument(std::format("callback_data is {} bytes, limit is 64", encoded.size()));
    return button(std::move(text), std::move(encoded));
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
