export module cbot.tg.types;
import std;
import cbot.json;

// Bot API objects. Field names match the API so cbot.json maps them by reflection; optional API
// fields are std::optional. Only what cbot uses is typed — everything else stays reachable as raw
// JSON (bot context) or via api::call with your own structs.
export namespace cbot::tg {

using chat_id_t = std::variant<std::int64_t, std::string>;  // numeric id or "@channelusername"

struct user {
  std::int64_t id = 0;
  bool is_bot = false;
  std::string first_name;
  std::optional<std::string> last_name;
  std::optional<std::string> username;
  std::optional<std::string> language_code;
};

struct chat {
  std::int64_t id = 0;
  std::string type;
  std::optional<std::string> title;
  std::optional<std::string> username;
  std::optional<std::string> first_name;
  std::optional<std::string> last_name;
};

struct message_entity {
  std::string type;
  std::int64_t offset = 0;
  std::int64_t length = 0;
  std::optional<std::string> url;
};

struct photo_size {
  std::string file_id;
  std::string file_unique_id;
  int width = 0;
  int height = 0;
  std::optional<std::int64_t> file_size;
};

struct animation {
  std::string file_id;
  std::string file_unique_id;
  int width = 0;
  int height = 0;
  int duration = 0;
  std::optional<photo_size> thumbnail;
  std::optional<std::string> file_name;
  std::optional<std::string> mime_type;
  std::optional<std::int64_t> file_size;
};

struct audio {
  std::string file_id;
  std::string file_unique_id;
  int duration = 0;
  std::optional<std::string> performer;
  std::optional<std::string> title;
  std::optional<std::string> file_name;
  std::optional<std::string> mime_type;
  std::optional<std::int64_t> file_size;
  std::optional<photo_size> thumbnail;
};

struct document {
  std::string file_id;
  std::string file_unique_id;
  std::optional<photo_size> thumbnail;
  std::optional<std::string> file_name;
  std::optional<std::string> mime_type;
  std::optional<std::int64_t> file_size;
};

struct video {
  std::string file_id;
  std::string file_unique_id;
  int width = 0;
  int height = 0;
  int duration = 0;
  std::optional<photo_size> thumbnail;
  std::optional<std::string> file_name;
  std::optional<std::string> mime_type;
  std::optional<std::int64_t> file_size;
};

struct video_note {
  std::string file_id;
  std::string file_unique_id;
  int length = 0;
  int duration = 0;
  std::optional<photo_size> thumbnail;
  std::optional<std::int64_t> file_size;
};

struct voice {
  std::string file_id;
  std::string file_unique_id;
  int duration = 0;
  std::optional<std::string> mime_type;
  std::optional<std::int64_t> file_size;
};

struct sticker {
  std::string file_id;
  std::string file_unique_id;
  std::string type;
  int width = 0;
  int height = 0;
  bool is_animated = false;
  bool is_video = false;
  std::optional<photo_size> thumbnail;
  std::optional<std::string> emoji;
  std::optional<std::string> set_name;
  std::optional<std::int64_t> file_size;
};

struct file {
  std::string file_id;
  std::string file_unique_id;
  std::optional<std::int64_t> file_size;
  std::optional<std::string> file_path;
};

struct inline_keyboard_button {
  std::string text;
  std::optional<std::string> url;
  std::optional<std::string> callback_data;
};

struct inline_keyboard_markup {
  std::vector<std::vector<inline_keyboard_button>> inline_keyboard;
};

struct message {
  std::int64_t message_id = 0;
  std::optional<tg::user> from;
  tg::chat chat;
  std::int64_t date = 0;
  std::optional<std::int64_t> edit_date;
  std::optional<std::string> media_group_id;
  std::optional<std::string> text;
  std::optional<std::vector<message_entity>> entities;
  std::optional<std::string> caption;
  std::optional<std::vector<message_entity>> caption_entities;
  std::optional<std::vector<photo_size>> photo;  // all sizes, smallest first
  std::optional<tg::animation> animation;
  std::optional<tg::audio> audio;
  std::optional<tg::document> document;
  std::optional<tg::video> video;
  std::optional<tg::video_note> video_note;
  std::optional<tg::voice> voice;
  std::optional<tg::sticker> sticker;
  std::shared_ptr<const message> reply_to_message;
  std::optional<inline_keyboard_markup> reply_markup;
};

struct callback_query {
  std::string id;
  tg::user from;
  std::optional<tg::message> message;
  std::optional<std::string> inline_message_id;
  std::string chat_instance;
  std::optional<std::string> data;
};

struct update {
  std::int64_t update_id = 0;
  std::optional<tg::message> message;
  std::optional<tg::message> edited_message;
  std::optional<tg::message> channel_post;
  std::optional<tg::message> edited_channel_post;
  std::optional<tg::callback_query> callback_query;
};

struct response_parameters {
  std::optional<std::int64_t> migrate_to_chat_id;
  std::optional<int> retry_after;
};

struct webhook_info {
  std::string url;
  bool has_custom_certificate = false;
  int pending_update_count = 0;
  std::optional<std::string> last_error_message;
};

// {"ok":..., "result":...} envelope of every Bot API reply.
template <class T>
struct api_response {
  bool ok = false;
  std::optional<T> result;
  std::optional<std::string> description;
  std::optional<int> error_code;
  std::optional<response_parameters> parameters;
};

}  // namespace cbot::tg
