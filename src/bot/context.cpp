module cbot.bot.context;
import std;
import cbot.error;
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

storage::kv_store& context::kv() {
  if (!kv_) throw cbot::error("no key-value store configured");
  return *kv_;
}

storage::sql_database& context::sql() {
  if (!sql_) throw cbot::error("no SQL database configured");
  return *sql_;
}

net::task<tg::sent_message> context::reply(std::string text, std::optional<tg::inline_keyboard_markup> keyboard) {
  auto* m = msg();
  if (!m) throw cbot::error("reply: this update has no chat");
  return api_->send_message({.chat_id = m->chat.id, .text = std::move(text), .reply_markup = std::move(keyboard)});
}

}  // namespace cbot::bot
