module cbot.tg.api;
import std;
import cbot.error;
import cbot.net;
import cbot.json;
import cbot.http.client;

namespace cbot::tg {

namespace {
thread_local upload_collector* t_upload = nullptr;
constexpr std::string_view attach_prefix = "attach://";
}  // namespace

transport make_transport(http::client& client, std::string base_url) {
  return [&client, origin = http::parse_origin(base_url)](http::request r) {
    return client.send(origin, std::move(r));
  };
}

std::optional<net::clock::time_point> api::reserve(std::string_view method, const chat_id_t* chat) {
  if (!limits.enabled) return std::nullopt;
  bool sends = method.starts_with("send") || method.starts_with("copy") || method.starts_with("forward") ||
               method.starts_with("edit");
  if (!sends) return std::nullopt;
  auto slot = std::max(net::clock::now(), global_next_);
  if (chat) {
    bool group = std::holds_alternative<std::string>(*chat) || std::get<std::int64_t>(*chat) < 0;
    auto key = std::visit([](const auto& v) { return std::format("{}", v); }, *chat);
    auto& next = chat_next_[key];
    slot = std::max(slot, next);
    next = slot + (group ? limits.group_interval : limits.chat_interval);
  }
  global_next_ = slot + limits.global_interval;
  return slot;
}

void begin_upload(upload_collector& c) { t_upload = &c; }
void end_upload() { t_upload = nullptr; }

std::string input_file::to_json() const {
  if (auto* s = std::get_if<std::string>(&src)) return *s;
  if (std::holds_alternative<std::monostate>(src)) throw std::invalid_argument("input_file is empty");
  if (!t_upload) throw std::logic_error("local input_file serialized outside an API call");
  auto name = std::format("file{}", t_upload->files.size());
  if (auto* p = std::get_if<std::filesystem::path>(&src)) {
    t_upload->files.push_back(http::part{name, p->filename().string(), "", *p});
  } else {
    auto& b = std::get<bytes_t>(src);
    t_upload->files.push_back(http::part{name, b.filename.empty() ? name : b.filename, "", b.data});
  }
  return std::string(attach_prefix) + name;
}

http::request api::make_request(std::string_view method, std::string json_body, upload_collector files) {
  http::request req{"POST", std::format("/bot{}/{}", token_, method), {}, {}};
  if (files.files.empty()) {
    req.body = std::move(json_body);
    req.hdrs.emplace("content-type", "application/json");
    return req;
  }
  // multipart: every top-level field becomes a part. A top-level field that is exactly
  // "attach://fileN" carries the file itself under the field's name; nested ones keep the reference.
  std::vector<http::part> parts;
  std::vector<bool> used(files.files.size(), false);
  for (auto& [key, value] : json::fields(json_body)) {
    std::optional<std::size_t> file;
    if (value.starts_with(attach_prefix)) {
      auto name = std::string_view(value).substr(attach_prefix.size());
      for (std::size_t i = 0; i < files.files.size() && !file; ++i)
        if (!used[i] && files.files[i].name == name) file = i;
    }
    if (file) {
      used[*file] = true;
      auto p = files.files[*file];
      p.name = key;
      parts.push_back(std::move(p));
    } else {
      parts.push_back(http::part{key, "", "", value});
    }
  }
  for (std::size_t i = 0; i < files.files.size(); ++i)
    if (!used[i]) parts.push_back(std::move(files.files[i]));
  req.multipart = http::make_multipart(std::move(parts));
  return req;
}

net::task<std::string> api::call_raw(std::string_view method, std::string json_params) {
  http::request req{"POST", std::format("/bot{}/{}", token_, method), {}, std::move(json_params)};
  req.hdrs.emplace("content-type", "application/json");
  auto result = co_await perform<json::raw_json>(std::string(method), std::move(req));
  co_return std::move(result.text);
}

net::task<std::vector<message>> api::send_media_group(const send_media_group_params& p) {
  if (p.media.size() < 2 || p.media.size() > 10)
    throw std::invalid_argument(std::format("sendMediaGroup: needs 2..10 items, got {}", p.media.size()));
  return call<std::vector<message>>("sendMediaGroup", p);
}

net::task<std::string> api::download(std::string file_id) {
  auto f = co_await get_file(file_id);
  if (!f.file_path)
    throw api_error(std::format("download {}: no file_path (file too big?)", file_id), 0, std::nullopt);
  auto resp = co_await send(http::request{"GET", std::format("/file/bot{}/{}", token_, *f.file_path), {}, {}});
  if (resp.status != 200)
    throw api_error(std::format("download {}: HTTP {}", file_id, resp.status), resp.status, std::nullopt);
  co_return std::move(resp.body);
}

net::task<sent_message> api::wrap_sent(net::task<message> t) { co_return sent_message(*this, co_await std::move(t)); }

net::task<void> api::answer_callback_query(const answer_callback_query_params& p) {
  co_await call<bool>("answerCallbackQuery", p);
}

// ---- sent_message ----

template <class P>
P sent_message::targeted() const {
  P p{};
  if (auto* c = std::get_if<chat_target>(&target_)) {
    p.chat_id = c->chat_id;
    p.message_id = c->message_id;
  } else {
    p.inline_message_id = std::get<std::string>(target_);
  }
  return p;
}

template <class P>
net::task<void> sent_message::edit(std::string_view method, P params) {
  std::string result;
  try {
    // chat messages come back as Message, inline ones as `true`
    result = (co_await api_->call<json::raw_json>(method, params)).text;
  } catch (const api_error& e) {
    if (!(e.code == 400 && std::string_view(e.what()).contains("message is not modified"))) throw;
    co_return;  // same content: nothing to do
  }
  if (result.starts_with('{')) {
    if (auto m = json::parse<message>(result)) msg_ = std::move(*m);
  }
}

net::task<void> sent_message::edit_text(std::string text, std::optional<inline_keyboard_markup> keyboard) {
  auto p = targeted<edit_message_text_params>();
  p.text = std::move(text);
  p.reply_markup = std::move(keyboard);
  return edit("editMessageText", std::move(p));
}

net::task<void> sent_message::edit_caption(std::string caption, std::optional<inline_keyboard_markup> keyboard) {
  auto p = targeted<edit_message_caption_params>();
  p.caption = std::move(caption);
  p.reply_markup = std::move(keyboard);
  return edit("editMessageCaption", std::move(p));
}

net::task<void> sent_message::edit_media(input_media media, std::optional<inline_keyboard_markup> keyboard) {
  auto p = targeted<edit_message_media_params>();
  p.media = std::move(media);
  p.reply_markup = std::move(keyboard);
  return edit("editMessageMedia", std::move(p));
}

net::task<void> sent_message::edit_keyboard(inline_keyboard_markup keyboard) {
  auto p = targeted<edit_message_reply_markup_params>();
  p.reply_markup = std::move(keyboard);
  return edit("editMessageReplyMarkup", std::move(p));
}

net::task<void> sent_message::remove() {
  auto* c = std::get_if<chat_target>(&target_);
  if (!c) throw std::logic_error("inline messages cannot be deleted");
  co_await api_->call<bool>("deleteMessage", delete_message_params{c->chat_id, c->message_id});
}

net::task<void> api::download(std::string file_id, std::filesystem::path to) {
  auto data = co_await download(std::move(file_id));
  co_await net::run_blocking([&] {
    std::ofstream out(to, std::ios::binary);
    out.write(data.data(), std::streamsize(data.size()));
    if (!out) throw std::runtime_error(std::format("cannot write '{}'", to.string()));
  });
}

}  // namespace cbot::tg
