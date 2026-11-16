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

// Fluent inline-keyboard builder; deducing `this` keeps chaining working on temporaries and lvalues:
//   keyboard{}.row().button("Yes", "yes").button("-1", vote{-1}).row().url("Docs", "https://...")
class keyboard {
 public:
  template <class Self>
  auto&& row(this Self&& self) {
    self.rows_.emplace_back();
    return std::forward<Self>(self);
  }

  template <class Self>
  auto&& button(this Self&& self, std::string text, std::string callback_data) {
    if (callback_data.size() > 64)  // Bot API limit, in bytes
      throw std::invalid_argument(std::format("callback_data is {} bytes, limit is 64", callback_data.size()));
    self.current().push_back({.text = std::move(text), .callback_data = std::move(callback_data)});
    return std::forward<Self>(self);
  }

  // Typed data, routed back with router::on_callback<T>.
  template <class Self, class T>
    requires(!std::convertible_to<const T&, std::string> && std::is_aggregate_v<T>)
  auto&& button(this Self&& self, std::string text, const T& data) {
    return std::forward<Self>(self).button(std::move(text), encode_callback(data));
  }

  template <class Self>
  auto&& url(this Self&& self, std::string text, std::string url) {
    self.current().push_back({.text = std::move(text), .url = std::move(url)});
    return std::forward<Self>(self);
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

}  // namespace cbot::tg
