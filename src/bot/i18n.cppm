// Translations by the user's language.
export module cbot.bot.i18n;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

export namespace cbot {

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

}  // namespace cbot
