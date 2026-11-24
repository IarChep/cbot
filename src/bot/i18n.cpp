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
      {"cbot.failed", "Something went wrong, please try again.", "Что-то пошло не так, попробуйте ещё раз."},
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

std::optional<std::string> i18n::find(std::string_view language_code, std::string_view key) const {
  auto lang = language_code.substr(0, language_code.find('-'));
  if (lang.empty()) lang = default_;
  for (auto l : {lang, std::string_view(default_)})
    if (auto t = texts_.find(l); t != texts_.end())
      if (auto it = t->second.find(key); it != t->second.end()) return it->second;
  return std::nullopt;
}

std::vector<std::pair<std::string, std::string>> i18n::translations(std::string_view key) const {
  std::vector<std::pair<std::string, std::string>> out;
  for (auto& [lang, table] : texts_)
    if (auto it = table.find(key); it != table.end()) out.emplace_back(lang, it->second);
  return out;
}

std::vector<std::string> i18n::languages() const {
  std::vector<std::string> out;
  for (auto& [lang, table] : texts_) out.push_back(lang);
  return out;
}

std::optional<std::vector<std::size_t>> format_arguments(std::string_view text) {
  std::set<std::size_t> used;
  std::size_t next = 0;
  bool automatic = false, manual = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '}') {
      if (i + 1 < text.size() && text[i + 1] == '}') {
        ++i;
        continue;
      }
      return std::nullopt;
    }
    if (text[i] != '{') continue;
    if (i + 1 < text.size() && text[i + 1] == '{') {
      ++i;
      continue;
    }
    auto end = text.find('}', i);
    if (end == text.npos) return std::nullopt;
    auto spec = text.substr(i + 1, end - i - 1);
    auto id = spec.substr(0, spec.find(':'));
    if (id.empty()) {
      automatic = true;
      used.insert(next++);
    } else {
      std::size_t n = 0;
      auto [p, ec] = std::from_chars(id.data(), id.data() + id.size(), n);
      if (ec != std::errc() || p != id.data() + id.size()) return std::nullopt;
      manual = true;
      used.insert(n);
    }
    if (automatic && manual) return std::nullopt;
    i = end;
  }
  return std::vector<std::size_t>(used.begin(), used.end());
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
