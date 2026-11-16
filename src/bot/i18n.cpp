module cbot.bot.i18n;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

namespace cbot {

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

std::string i18n::get(std::string_view lang, std::string_view key) const {
  for (auto l : {lang, std::string_view(default_)}) {
    if (auto t = texts_.find(l); t != texts_.end())
      if (auto it = t->second.find(key); it != t->second.end()) return it->second;
  }
  return std::string(key);
}

std::string i18n::lang_of(const context& c) const {
  auto* u = c.user();
  if (!u || !u->language_code || u->language_code->empty()) return default_;
  auto code = *u->language_code;
  return code.substr(0, code.find('-'));
}

}  // namespace cbot
