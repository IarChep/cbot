module cbot.bot.i18n;
import std;
import cbot.json;

namespace cbot {

namespace {

// What cbot itself says (usage hints, dialog retries, /cancel); a bot overrides them with add().
std::string_view builtin(std::string_view lang, std::string_view key) {
  struct text {
    std::string_view key, en, ru;
  };
  static constexpr text texts[] = {
      {"cbot.usage", "Usage: /{} {}", "Формат: /{} {}"},
      {"cbot.retry", "That doesn't look right, please try again.", "Не подходит, попробуйте ещё раз."},
      {"cbot.cancelled", "Cancelled.", "Отменено."},
      {"cbot.nothing_to_cancel", "Nothing to cancel.", "Нечего отменять."},
      {"cbot.button_stale", "This button is out of date.", "Кнопка устарела."},
      {"cbot.help_title", "Commands:", "Команды:"},
      {"cbot.help_unknown", "No such command: /{}", "Нет такой команды: /{}"},
  };
  for (auto& t : texts)
    if (t.key == key) return lang == "ru" ? t.ru : t.en;
  return {};
}

}  // namespace

i18n& i18n::add(std::string lang, std::string key, std::string text) {
  texts_[std::move(lang)].insert_or_assign(std::move(key), std::move(text));
  return *this;
}

i18n& i18n::load_json(std::string lang, std::string_view json_object) {
  auto& table = texts_[std::move(lang)];
  for (auto& [k, v] : json::fields(json_object)) table.insert_or_assign(std::move(k), std::move(v));
  return *this;
}

i18n& i18n::load_dir(const std::filesystem::path& dir) {
  for (auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".json") continue;
    std::ifstream f(entry.path(), std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(f), {}};
    load_json(entry.path().stem().string(), text);
  }
  return *this;
}

std::string i18n::get(std::string_view language_code, std::string_view key) const {
  auto lang = language_code.substr(0, language_code.find('-'));
  if (lang.empty()) lang = default_;
  for (auto l : {lang, std::string_view(default_)}) {
    if (auto t = texts_.find(l); t != texts_.end())
      if (auto it = t->second.find(key); it != t->second.end()) return it->second;
  }
  for (auto l : {lang, std::string_view(default_)})
    if (auto b = builtin(l, key); !b.empty()) return std::string(b);
  return std::string(key);
}

}  // namespace cbot
