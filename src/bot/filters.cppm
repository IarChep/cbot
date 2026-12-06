// What media a message carries (module on::media rules) and deep links.
export module cbot.bot.filters;
import std;
import cbot.tg.api;
import cbot.bot.context;

export namespace cbot {

enum class media_kind { photo, video, animation, audio, document, voice, video_note, sticker };

// Which media the message carries (animations also carry `document`; animation wins).
std::optional<media_kind> kind_of(const tg::message& m);

// https://t.me/<bot>?start=<payload>; the payload (1..64 of A-Z a-z 0-9 _ -) arrives as
// c.args() of the /start command.
std::string deep_link(std::string_view bot_username, std::string_view payload);

}  // namespace cbot
