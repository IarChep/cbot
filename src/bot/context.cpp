module cbot.bot.context;
import std;
import cbot.error;
import cbot.json;
import cbot.net;
import cbot.storage;
import cbot.tg.api;

namespace cbot::bot {

const tg::message* context::msg() const noexcept {
  for (auto* m : {&upd_.message, &upd_.edited_message, &upd_.channel_post, &upd_.edited_channel_post})
    if (*m) return &**m;
  if (upd_.callback_query && upd_.callback_query->message) return &*upd_.callback_query->message;
  return nullptr;
}

std::string_view context::text() const noexcept {
  auto* m = msg();
  if (!m || callback()) return {};  // a button press has no text of its own
  if (m->text) return *m->text;
  if (m->caption) return *m->caption;
  return {};
}

const tg::user* context::user() const noexcept {
  if (upd_.callback_query) return &upd_.callback_query->from;
  auto* m = msg();
  return m && m->from ? &*m->from : nullptr;
}

std::optional<std::int64_t> context::chat_id() const noexcept {
  auto* m = msg();
  return m ? std::optional(m->chat.id) : std::nullopt;
}

std::int64_t context::require_chat() const {
  auto id = chat_id();
  if (!id) throw cbot::error("this update has no chat");
  return *id;
}

storage::kv_store& context::kv() {
  if (!kv_) throw cbot::error("no key-value store configured");
  return *kv_;
}

storage::sql_database& context::sql() {
  if (!sql_) throw cbot::error("no SQL database configured");
  return *sql_;
}

net::task<tg::sent_message> context::reply(std::string text, std::optional<tg::inline_keyboard_markup> keyboard) {
  tg::send_message p{.chat_id = require_chat(), .text = std::move(text)};
  if (keyboard) p.reply_markup = std::move(*keyboard);
  return api_->send(p);
}

net::task<tg::sent_message> context::reply_photo(tg::input_file photo, std::optional<std::string> caption) {
  return reply(tg::send_photo{.photo = std::move(photo), .caption = std::move(caption)});
}

net::task<tg::sent_message> context::reply_document(tg::input_file document, std::optional<std::string> caption) {
  return reply(tg::send_document{.document = std::move(document), .caption = std::move(caption)});
}

net::task<void> context::answer(std::string text, bool alert) {
  auto* q = callback();
  if (!q || answered_) co_return;
  answered_ = true;
  tg::answer_callback_query p{.callback_query_id = q->id};
  if (!text.empty()) p.text = std::move(text);
  if (alert) p.show_alert = true;
  co_await api_->answer_callback_query(p);
}

net::task<void> context::edit(std::string text, std::optional<tg::inline_keyboard_markup> keyboard) {
  auto* m = msg();
  if (!m) throw cbot::error("edit: this update has no message");
  tg::sent_message target(*api_, *m);  // lives in this frame while the edit runs
  co_await target.edit_text(std::move(text), std::move(keyboard));
}

std::string context::fsm_key() const {
  auto* u = user();
  return std::format("fsm:{}:{}", require_chat(), u ? u->id : 0);
}

// ---- fsm ----

std::int64_t fsm::unix_now() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

net::task<fsm::record> fsm::load() {
  auto raw = co_await c_->kv().get(c_->fsm_key());
  record r;
  if (raw) {
    auto v = json::parse<record>(*raw);
    if (!v) throw storage_error(std::format("fsm record: {}", v.error()));
    r = std::move(*v);
    if (r.expires != 0 && unix_now() >= r.expires) {  // abandoned conversation: forget it
      r = record{};
      co_await c_->kv().remove(c_->fsm_key());
    }
  }
  c_->state_cache = r.state;
  co_return r;
}

net::task<void> fsm::save(record r) {
  c_->state_cache = r.state;
  if (r.state.empty() && r.data.text.empty())
    co_await c_->kv().remove(c_->fsm_key());
  else
    co_await c_->kv().set(c_->fsm_key(), json::serialize(r));
}

net::task<void> fsm::clear() {
  c_->state_cache = std::string();
  co_await c_->kv().remove(c_->fsm_key());
}

net::task<std::string> fsm::current() {
  if (!c_->state_cache) co_await load();
  co_return *c_->state_cache;
}

}  // namespace cbot::bot
