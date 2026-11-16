module cbot.bot.filters;
import std;
import cbot.json;
import cbot.log;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

namespace cbot {

predicate F::text() {
  return predicate([](const context& c) { return !c.text().empty(); });
}
predicate F::text_is(std::string s) {
  return predicate([s = std::move(s)](const context& c) { return c.text() == s; });
}
predicate F::text_starts_with(std::string prefix) {
  return predicate([p = std::move(prefix)](const context& c) { return c.text().starts_with(p); });
}
predicate F::text_contains(std::string part) {
  return predicate([p = std::move(part)](const context& c) { return c.text().contains(p); });
}
predicate F::regex(std::string pattern) {
  return predicate([re = std::regex(pattern)](const context& c) {
    auto t = c.text();
    return std::regex_search(t.begin(), t.end(), re);
  });
}
predicate F::private_chat() {
  return predicate([](const context& c) { return c.msg() && c.msg()->chat.type == "private"; });
}
predicate F::group_chat() {
  return predicate([](const context& c) {
    return c.msg() && (c.msg()->chat.type == "group" || c.msg()->chat.type == "supergroup");
  });
}
predicate F::channel() {
  return predicate([](const context& c) { return c.msg() && c.msg()->chat.type == "channel"; });
}
predicate F::media(media_kind kind) {
  return predicate([kind](const context& c) { return !c.callback() && c.msg() && kind_of(*c.msg()) == kind; });
}
predicate F::from(std::int64_t user_id) {
  return predicate([user_id](const context& c) { return c.user() && c.user()->id == user_id; });
}
predicate F::chat(std::int64_t chat_id) {
  return predicate([chat_id](const context& c) { return c.chat_id() == chat_id; });
}
predicate F::reply() {
  return predicate([](const context& c) { return c.msg() && c.msg()->reply_to_message; });
}
predicate F::callback_data_starts_with(std::string prefix) {
  return predicate([p = std::move(prefix)](const context& c) {
    return c.callback() && c.callback()->data.value_or("").starts_with(p);
  });
}


std::string deep_link(std::string_view bot_username, std::string_view payload) {
  bool ok = !payload.empty() && payload.size() <= 64 && std::ranges::all_of(payload, [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
  });
  if (!ok) throw std::invalid_argument("deep link payload must be 1..64 characters of A-Z a-z 0-9 _ -");
  return std::format("https://t.me/{}?start={}", bot_username, payload);
}

}  // namespace cbot
