export module cbot.tg.api:keyboard;
import std;
import cbot.tg.types;

export namespace cbot::tg {

// Fluent inline-keyboard builder; deducing `this` keeps chaining working on temporaries and lvalues:
//   keyboard{}.row().button("Yes", "yes").button("No", "no").row().url("Docs", "https://...")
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
    self.current().push_back({std::move(text), std::nullopt, std::move(callback_data)});
    return std::forward<Self>(self);
  }

  template <class Self>
  auto&& url(this Self&& self, std::string text, std::string url) {
    self.current().push_back({std::move(text), std::move(url), std::nullopt});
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
