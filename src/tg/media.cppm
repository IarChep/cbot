export module cbot.tg.api:media;
import std;
import cbot.http.message;
import cbot.tg.types;

export namespace cbot::tg {

// A file to send: an existing file_id, an HTTP URL Telegram fetches itself, a local path, or bytes.
// Local paths and bytes make the request multipart automatically.
struct input_file {
  struct bytes_t {
    std::string data;
    std::string filename;
  };
  std::variant<std::monostate, std::string, std::filesystem::path, bytes_t> src;

  static input_file id(std::string file_id) { return {std::move(file_id)}; }
  static input_file from_url(std::string url) { return {std::move(url)}; }
  static input_file path(std::filesystem::path p) { return {std::move(p)}; }
  static input_file from_bytes(std::string data, std::string filename) {
    return {bytes_t{std::move(data), std::move(filename)}};
  }

  // JSON value: the id / URL as is; a local file registers itself with the upload in progress
  // and becomes "attach://<name>".
  std::string to_json() const;
};

// Collects local files while parameters are serialized (see api::call).
struct upload_collector {
  std::vector<http::part> files;
};
void begin_upload(upload_collector& c);
void end_upload();

struct reply_parameters {
  std::int64_t message_id = 0;
  std::optional<chat_id_t> chat_id;
};

// --- InputMedia (albums, editMessageMedia) ---
struct input_media_photo {
  static constexpr std::string_view json_type = "photo";
  input_file media;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<bool> has_spoiler;
};
struct input_media_video {
  static constexpr std::string_view json_type = "video";
  input_file media;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> width;
  std::optional<int> height;
  std::optional<int> duration;
  std::optional<bool> supports_streaming;
  std::optional<bool> has_spoiler;
};
struct input_media_animation {
  static constexpr std::string_view json_type = "animation";
  input_file media;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> width;
  std::optional<int> height;
  std::optional<int> duration;
  std::optional<bool> has_spoiler;
};
struct input_media_audio {
  static constexpr std::string_view json_type = "audio";
  input_file media;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> duration;
  std::optional<std::string> performer;
  std::optional<std::string> title;
};
struct input_media_document {
  static constexpr std::string_view json_type = "document";
  input_file media;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
};
using input_media =
    std::variant<input_media_photo, input_media_video, input_media_animation, input_media_audio, input_media_document>;

// --- send* parameters (Bot API names; use designated initializers) ---
struct send_message_params {
  static constexpr std::string_view method = "sendMessage";
  chat_id_t chat_id;
  std::string text;
  std::optional<std::string> parse_mode;
  std::optional<std::vector<message_entity>> entities;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_photo_params {
  static constexpr std::string_view method = "sendPhoto";
  chat_id_t chat_id;
  input_file photo;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<bool> has_spoiler;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_video_params {
  static constexpr std::string_view method = "sendVideo";
  chat_id_t chat_id;
  input_file video;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> duration;
  std::optional<int> width;
  std::optional<int> height;
  std::optional<bool> supports_streaming;
  std::optional<bool> has_spoiler;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_animation_params {
  static constexpr std::string_view method = "sendAnimation";
  chat_id_t chat_id;
  input_file animation;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> duration;
  std::optional<int> width;
  std::optional<int> height;
  std::optional<bool> has_spoiler;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_audio_params {
  static constexpr std::string_view method = "sendAudio";
  chat_id_t chat_id;
  input_file audio;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> duration;
  std::optional<std::string> performer;
  std::optional<std::string> title;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_document_params {
  static constexpr std::string_view method = "sendDocument";
  chat_id_t chat_id;
  input_file document;
  std::optional<input_file> thumbnail;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_voice_params {
  static constexpr std::string_view method = "sendVoice";
  chat_id_t chat_id;
  input_file voice;
  std::optional<std::string> caption;
  std::optional<std::string> parse_mode;
  std::optional<int> duration;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_video_note_params {
  static constexpr std::string_view method = "sendVideoNote";
  chat_id_t chat_id;
  input_file video_note;
  std::optional<input_file> thumbnail;
  std::optional<int> duration;
  std::optional<int> length;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_sticker_params {
  static constexpr std::string_view method = "sendSticker";
  chat_id_t chat_id;
  input_file sticker;
  std::optional<std::string> emoji;
  std::optional<inline_keyboard_markup> reply_markup;
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct send_media_group_params {
  chat_id_t chat_id;
  std::vector<input_media> media;  // 2..10 items
  std::optional<tg::reply_parameters> reply_parameters;
  std::optional<bool> disable_notification;
};
struct get_file_params {
  std::string file_id;
};

}  // namespace cbot::tg
