module cbot.tg.api;
import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.http.client;

namespace cbot::tg {

namespace {
constexpr std::string_view attach_prefix = "attach://";
}  // namespace

transport make_transport(http::client& client, std::string base_url) {
  return [&client, origin = http::parse_origin(base_url)](http::request r) {
    return client.send(origin, std::move(r));
  };
}

std::optional<clock::time_point> api::reserve(std::string_view method, const chat_id_t* chat) {
  if (!limits.enabled) return std::nullopt;
  bool sends = method.starts_with("send") || method.starts_with("copy") || method.starts_with("forward") ||
               method.starts_with("edit");
  if (!sends) return std::nullopt;
  auto now = cbot::now();
  if (now - last_sweep_ > std::max(limits.chat_interval, limits.group_interval)) {
    std::erase_if(chat_next_, [&](const auto& kv) { return kv.second <= now; });  // their next slot is free anyway
    last_sweep_ = now;
  }
  auto slot = now;
  std::unordered_map<std::string, clock::time_point>::iterator chat_slot;
  bool group = false;
  if (chat) {
    group = std::holds_alternative<std::string>(*chat) || std::get<std::int64_t>(*chat) < 0;
    auto key = std::visit([](const auto& v) { return std::format("{}", v); }, *chat);
    chat_slot = chat_next_.try_emplace(std::move(key), clock::time_point{}).first;
    slot = std::max(slot, chat_slot->second);
  }
  // the chat's own slot first, then the bot-wide one at or after it
  if (limits.global && limits.global_interval.count() > 0) slot = limits.global->reserve(slot, limits.global_interval);
  if (chat) chat_slot->second = slot + (group ? limits.group_interval : limits.chat_interval);
  return slot;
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

task<std::string> api::call_raw(std::string_view method, std::string json_params) {
  http::request req{"POST", std::format("/bot{}/{}", token_, method), {}, std::move(json_params)};
  req.hdrs.emplace("content-type", "application/json");
  auto result = co_await perform<json::raw_json>(std::string(method), std::move(req));
  co_return std::move(result.text);
}

task<std::string> api::download(std::string file_id) {
  auto f = co_await get_file({.file_id = file_id});
  if (!f.file_path)
    throw api_error(std::format("download {}: no file_path (file too big?)", file_id), 0, std::nullopt);
  auto resp = co_await raw_request(http::request{"GET", std::format("/file/bot{}/{}", token_, *f.file_path), {}, {}});
  if (resp.status != 200)
    throw api_error(std::format("download {}: HTTP {}", file_id, resp.status), resp.status, std::nullopt);
  co_return std::move(resp.body);
}

task<sent_message> api::wrap_sent(task<message> t) { co_return sent_message(*this, co_await std::move(t)); }

// ---- sent_message ----

sent_message::sent_message(api& a, message m)
    : api_(&a), target_(chat_target{m.chat.id, m.message_id}), msg_(std::make_shared<const message>(std::move(m))) {}
sent_message::sent_message(api& a, std::string inline_message_id) : api_(&a), target_(std::move(inline_message_id)) {}
sent_message::sent_message(api& a, std::int64_t chat_id, std::int64_t message_id)
    : api_(&a), target_(chat_target{chat_id, message_id}) {}
sent_message::sent_message(const sent_message&) = default;
sent_message::sent_message(sent_message&&) noexcept = default;
sent_message& sent_message::operator=(const sent_message&) = default;
sent_message& sent_message::operator=(sent_message&&) noexcept = default;
sent_message::~sent_message() = default;

const message& sent_message::operator*() const {
  if (!msg_) throw std::logic_error("sent_message: an inline message has no Message");
  return *msg_;
}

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
task<void> sent_message::edit(P params) {
  std::string result;
  try {
    // chat messages come back as Message, inline ones as `true`
    result = (co_await api_->call<json::raw_json>(P::method, params)).text;
  } catch (const api_error& e) {
    if (!(e.code == 400 && std::string_view(e.what()).contains("message is not modified"))) throw;
    co_return;  // same content: nothing to do
  }
  if (result.starts_with('{')) {
    if (auto m = json::parse<message>(result)) msg_ = std::make_shared<const message>(std::move(*m));
  }
}

task<void> sent_message::edit_text(std::string text, std::optional<inline_keyboard_markup> keyboard) {
  auto p = targeted<edit_message_text>();
  p.text = std::move(text);
  p.reply_markup = std::move(keyboard);
  return edit(std::move(p));
}

task<void> sent_message::edit_caption(std::string caption, std::optional<inline_keyboard_markup> keyboard) {
  auto p = targeted<edit_message_caption>();
  p.caption = std::move(caption);
  p.reply_markup = std::move(keyboard);
  return edit(std::move(p));
}

task<void> sent_message::edit_media(input_media media, std::optional<inline_keyboard_markup> keyboard) {
  auto p = targeted<edit_message_media>();
  p.media = std::move(media);
  p.reply_markup = std::move(keyboard);
  return edit(std::move(p));
}

task<void> sent_message::edit_keyboard(inline_keyboard_markup keyboard) {
  auto p = targeted<edit_message_reply_markup>();
  p.reply_markup = std::move(keyboard);
  return edit(std::move(p));
}

task<void> sent_message::remove() {
  auto* c = std::get_if<chat_target>(&target_);
  if (!c) throw std::logic_error("inline messages cannot be deleted");
  co_await (*api_)(delete_message{.chat_id = c->chat_id, .message_id = c->message_id});
}

task<void> api::download(std::string file_id, std::filesystem::path to) {
  auto data = co_await download(std::move(file_id));
  co_await run_blocking([&] {
    std::ofstream out(to, std::ios::binary);
    out.write(data.data(), std::streamsize(data.size()));
    if (!out) throw std::runtime_error(std::format("cannot write '{}'", to.string()));
  });
}

}  // namespace cbot::tg
