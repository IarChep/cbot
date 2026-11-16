module cbot.bot.filters;
import std;
import cbot.tg.api;
import cbot.bot.context;

namespace cbot {

std::optional<media_kind> kind_of(const tg::message& m) {
  if (m.photo) return media_kind::photo;
  if (m.video) return media_kind::video;
  if (m.animation) return media_kind::animation;
  if (m.audio) return media_kind::audio;
  if (m.document) return media_kind::document;
  if (m.voice) return media_kind::voice;
  if (m.video_note) return media_kind::video_note;
  if (m.sticker) return media_kind::sticker;
  return std::nullopt;
}

predicate F::new_message() {
  return predicate([](const context& c) { return c.update().message.has_value(); });
}
predicate F::text() {
  return predicate([](const context& c) { return c.has_msg() && !c.callback() && c.msg().text.has_value(); });
}
predicate F::caption() {
  return predicate([](const context& c) { return c.has_msg() && !c.callback() && c.msg().caption.has_value(); });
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
  return predicate([](const context& c) { return c.has_chat() && c.chat().type == "private"; });
}
predicate F::group_chat() {
  return predicate([](const context& c) {
    return c.has_chat() && (c.chat().type == "group" || c.chat().type == "supergroup");
  });
}
predicate F::channel() {
  return predicate([](const context& c) { return c.has_chat() && c.chat().type == "channel"; });
}
predicate F::media(media_kind kind) {
  return predicate([kind](const context& c) { return c.has_msg() && !c.callback() && kind_of(c.msg()) == kind; });
}
predicate F::from(std::int64_t user_id) {
  return predicate([user_id](const context& c) { return c.has_user() && c.user().id == user_id; });
}
predicate F::chat(std::int64_t chat_id) {
  return predicate([chat_id](const context& c) { return c.has_chat() && c.chat_id() == chat_id; });
}
predicate F::reply() {
  return predicate([](const context& c) { return c.has_msg() && static_cast<bool>(c.msg().reply_to_message); });
}
predicate F::callback() {
  return predicate([](const context& c) { return c.callback() != nullptr; });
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
