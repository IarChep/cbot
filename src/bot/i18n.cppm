// Translations by the user's language.
export module cbot.bot.i18n;
import std;

export namespace cbot {

// Texts per language with std::format placeholders: c.tr("hello", name). Language = the user's
// language_code without region ("ru-RU" -> "ru"); falls back to the default language, then to cbot's
// built-in texts ("cbot.*" keys, en and ru), then to the key itself.
class i18n {
 public:
  explicit i18n(std::string default_lang = "en") : default_(std::move(default_lang)) {}

  i18n& add(std::string lang, std::string key, std::string text);
  i18n& load_json(std::string lang, std::string_view json_object);  // {"key": "text", ...}
  i18n& load_dir(const std::filesystem::path& dir);                  // <lang>.json files

  // `language_code` as Telegram sends it ("ru-RU"), or empty.
  std::string get(std::string_view language_code, std::string_view key) const;
  // The text for the user's language or the default language; nullopt when neither has the key.
  std::optional<std::string> find(std::string_view language_code, std::string_view key) const;
  // Languages that have `key` / that do not.
  std::vector<std::pair<std::string, std::string>> translations(std::string_view key) const;  // (lang, text)
  std::vector<std::string> languages() const;

  template <class... A>
  std::string tr(std::string_view language_code, std::string_view key, A&&... args) const {
    auto text = get(language_code, key);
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

// The argument indexes a std::format string uses ({} and {0} alike), nullopt if it is not one.
std::optional<std::vector<std::size_t>> format_arguments(std::string_view text);

}  // namespace cbot
