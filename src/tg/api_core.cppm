export module cbot.tg.api:core;
import std;
import cbot.error;
import cbot.log;
import cbot.net;
import cbot.json;
import cbot.http.client;
import cbot.tg.types;
import :media;
import :sent_message;

export namespace cbot::tg {

// Sends one HTTP request to the Bot API server; swap it in tests.
using transport = std::move_only_function<net::task<http::response>(http::request)>;

transport make_transport(http::client& client, std::string base_url = "https://api.telegram.org");

struct no_params {};

// Outgoing limits (Telegram: ~30 messages/s overall, ~1/s per chat, ~20/min per group). Applied to
// send*/copy*/forward*/edit* calls: each reserves the next free slot in arrival order and waits for it.
struct rate_limits {
  bool enabled = true;
  std::chrono::milliseconds global_interval{34};
  std::chrono::milliseconds chat_interval{1000};
  std::chrono::milliseconds group_interval{3000};  // chats with negative ids and @channels
};

class api {
 public:
  api(std::string token, transport t) : token_(std::move(token)), transport_(std::move(t)) {}

  // POST /bot<token>/<method> with `params` as JSON; returns `result` parsed as R.
  // API errors throw api_error("<method>: <description>"); 429 waits retry_after and retries.
  // Parameters are serialized before this returns (nothing dangles); local input_files turn the
  // request into multipart/form-data.
  template <class R, class P = no_params>
  net::task<R> call(std::string_view method, const P& params = {});

  // Same, untyped: JSON in, JSON text of `result` out.
  net::task<std::string> call_raw(std::string_view method, std::string json_params);

  net::task<user> get_me() { return call<user>("getMe"); }

  // --- sending: the result can be edited later ---
  net::task<sent_message> send_message(const send_message_params& p) { return sent("sendMessage", p); }
  net::task<sent_message> send_photo(const send_photo_params& p) { return sent("sendPhoto", p); }
  net::task<sent_message> send_video(const send_video_params& p) { return sent("sendVideo", p); }
  net::task<sent_message> send_animation(const send_animation_params& p) { return sent("sendAnimation", p); }
  net::task<sent_message> send_audio(const send_audio_params& p) { return sent("sendAudio", p); }
  net::task<sent_message> send_document(const send_document_params& p) { return sent("sendDocument", p); }
  net::task<sent_message> send_voice(const send_voice_params& p) { return sent("sendVoice", p); }
  net::task<sent_message> send_video_note(const send_video_note_params& p) { return sent("sendVideoNote", p); }
  net::task<sent_message> send_sticker(const send_sticker_params& p) { return sent("sendSticker", p); }
  net::task<void> answer_callback_query(const answer_callback_query_params& p);
  // Any send* parameters that name their method (send_photo_params::method == "sendPhoto").
  template <class P>
    requires requires { P::method; }
  net::task<sent_message> send(const P& params) {
    return sent(P::method, params);
  }
  // Albums: 2..10 items, else std::invalid_argument before anything is sent.
  net::task<std::vector<message>> send_media_group(const send_media_group_params& p);

  // --- receiving files ---
  net::task<file> get_file(std::string file_id) { return call<file>("getFile", get_file_params{std::move(file_id)}); }
  net::task<std::string> download(std::string file_id);
  net::task<void> download(std::string file_id, std::filesystem::path to);

  const std::string& token() const noexcept { return token_; }

  rate_limits limits;
  // Direct access to the transport (file downloads).
  net::task<http::response> send(http::request r) { return transport_(std::move(r)); }

 private:
  template <class R>
  net::task<R> perform(std::string method, http::request req, std::optional<net::clock::time_point> not_before = {});
  // Reserves a send slot for `method` (to `chat`, if known); nullopt = not rate limited.
  std::optional<net::clock::time_point> reserve(std::string_view method, const chat_id_t* chat);
  template <class P>
  http::request build_request(std::string_view method, const P& params);
  template <class P>
  net::task<sent_message> sent(std::string_view method, const P& params) {
    return wrap_sent(call<message>(method, params));
  }
  net::task<sent_message> wrap_sent(net::task<message> t);
  http::request make_request(std::string_view method, std::string json_body, upload_collector files);

  std::string token_;
  transport transport_;
  net::clock::time_point global_next_{};
  std::unordered_map<std::string, net::clock::time_point> chat_next_;
};

}  // namespace cbot::tg

namespace cbot::tg {

constexpr int max_retries = 3;

[[noreturn]] void throw_api_error(std::string_view method, std::string_view description, int code,
                                  std::optional<int> retry_after) {
  throw api_error(std::format("{}: {}", method, description), code, retry_after);
}

template <class R>
net::task<R> api::perform(std::string method, http::request req, std::optional<net::clock::time_point> not_before) {
  if (not_before) {
    auto wait = std::chrono::ceil<std::chrono::milliseconds>(*not_before - net::clock::now());
    if (wait.count() > 0) co_await net::sleep(wait);
  }
  for (int attempt = 0;; ++attempt) {
    auto resp = co_await transport_(req);
    auto env = json::parse<api_response<R>>(resp.body);
    if (!env) {
      // not a Bot API envelope (proxy error page, 5xx, ...)
      throw_api_error(method, std::format("HTTP {} {}: {}", resp.status, resp.reason, env.error()), resp.status,
                      std::nullopt);
    }
    if (env->ok && env->result) co_return std::move(*env->result);
    auto code = env->error_code.value_or(resp.status);
    std::optional<int> retry;
    if (env->parameters) retry = env->parameters->retry_after;
    if (code == 429 && retry && attempt < max_retries) {
      log::warn("{}: rate limited, retrying in {} s", method, *retry);
      co_await net::sleep(std::chrono::seconds(*retry));
      continue;
    }
    throw_api_error(method, env->description.value_or(env->ok ? "missing result" : "unknown error"), code, retry);
  }
}

template <class P>
http::request api::build_request(std::string_view method, const P& params) {
  upload_collector files;
  begin_upload(files);
  std::string body;
  try {
    body = json::serialize(params);
  } catch (...) {
    end_upload();
    throw;
  }
  end_upload();
  return make_request(method, std::move(body), std::move(files));
}

template <class R, class P>
net::task<R> api::call(std::string_view method, const P& params) {
  const chat_id_t* chat = nullptr;
  if constexpr (requires { params.chat_id; }) {
    using C = std::remove_cvref_t<decltype(params.chat_id)>;
    if constexpr (std::same_as<C, chat_id_t>)
      chat = &params.chat_id;
    else if constexpr (std::same_as<C, std::optional<chat_id_t>>)
      chat = params.chat_id ? &*params.chat_id : nullptr;
  }
  auto slot = reserve(method, chat);
  return perform<R>(std::string(method), build_request(method, params), slot);
}

}  // namespace cbot::tg
