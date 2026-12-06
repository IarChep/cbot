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

std::string deep_link(std::string_view bot_username, std::string_view payload) {
  bool ok = !payload.empty() && payload.size() <= 64 && std::ranges::all_of(payload, [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
  });
  if (!ok) throw std::invalid_argument("deep link payload must be 1..64 characters of A-Z a-z 0-9 _ -");
  return std::format("https://t.me/{}?start={}", bot_username, payload);
}

}  // namespace cbot
