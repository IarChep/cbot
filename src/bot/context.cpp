module cbot.bot.context;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage;
import cbot.storage.database;
import cbot.tg.api;
import cbot.bot.update_info;

namespace cbot {

// ---- bot_base ----

tg::api& bot_base::api() {
  auto i = shard_id();
  if (i >= api_.size() || !api_[i]) throw cbot::error("the bot has not started yet");
  return *api_[i];
}
storage::database& bot_base::db() {
  auto i = shard_id();
  if (i >= db_.size() || !db_[i]) throw cbot::error("storage is opened when the bot starts");
  return *db_[i];
}
const tg::user& bot_base::me() const {
  if (!me_) throw cbot::error("me() is known after the bot has started");
  return *me_;
}

std::string html(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char ch : text) {
    switch (ch) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      default: out += ch;
    }
  }
  return out;
}

// ---- context ----

context::context(services& s, tg::update u, std::string raw) : s_(&s), raw_(std::move(raw)) {
  upd_.push_back(std::move(u));
  info_ = inspect(upd_.back());
}

context::~context() = default;

void context::replace_update(tg::update u, std::string raw) {
  upd_.push_back(std::move(u));
  raw_ = std::move(raw);
  info_ = inspect(upd_.back());
  command_.clear();
  args_.clear();
  answered_ = false;
}

const tg::message& context::msg() const {
  if (!info_.message) throw cbot::error(std::format("this update ({}) has no message", info_.kind));
  return *info_.message;
}
const tg::user& context::user() const {
  if (!info_.from) throw cbot::error(std::format("this update ({}) has no user", info_.kind));
  return *info_.from;
}
const tg::chat& context::chat() const {
  if (!info_.chat) throw cbot::error(std::format("this update ({}) has no chat", info_.kind));
  return *info_.chat;
}

std::string_view context::text() const noexcept {
  if (!info_.message || callback()) return {};  // a button press has no text of its own
  if (info_.message->text) return *info_.message->text;
  if (info_.message->caption) return *info_.message->caption;
  return {};
}

void context::parse_command(std::string_view bot_username) {
  command_.clear();
  args_.clear();
  auto& u = upd_.back();
  if (!u.message || !u.message->text) return;
  std::string_view t = *u.message->text;
  if (!t.starts_with('/')) return;
  auto end = t.find_first_of(" \n");
  auto head = t.substr(1, end == t.npos ? t.npos : end - 1);
  auto name = head;
  if (auto at = head.find('@'); at != head.npos) {
    auto mention = head.substr(at + 1);
    name = head.substr(0, at);
    auto same = std::ranges::equal(mention, bot_username, [](char a, char b) {
      return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
    if (!bot_username.empty() && !same) return;  // addressed to another bot
  }
  command_ = name;
  auto rest = end == t.npos ? std::string_view() : t.substr(end + 1);
  rest.remove_prefix(std::min(rest.find_first_not_of(" \n"), rest.size()));
  args_ = rest;
}

storage::database& context::db() {
  if (!s_->db) throw cbot::error("no storage configured");
  return *s_->db;
}

bot_base& context::bot() {
  if (!s_->owner) throw cbot::error("c.bot() is available in a bot started with bot::run()");
  return *s_->owner;
}

const i18n& context::texts() const {
  static const i18n builtin;
  return s_->texts ? *s_->texts : builtin;
}

std::string_view context::language() const noexcept {
  return info_.from && info_.from->language_code ? std::string_view(*info_.from->language_code) : std::string_view();
}

namespace {

using reply_markup_t = decltype(tg::send_message::reply_markup);

reply_markup_t to_reply_markup(markup m) {
  return std::visit(
      []<class M>(M&& v) -> reply_markup_t {
        if constexpr (std::same_as<std::remove_cvref_t<M>, std::monostate>)
          return std::nullopt;
        else
          return std::move(v);
      },
      std::move(m));
}

}  // namespace

task<tg::sent_message> context::reply(std::string text, markup m) {
  tg::send_message p{.chat_id = chat_id(), .text = std::move(text)};
  p.reply_markup = to_reply_markup(std::move(m));
  return api().send(std::move(p));
}

task<tg::sent_message> context::quote(std::string text, markup m) {
  tg::send_message p{.chat_id = chat_id(), .text = std::move(text)};
  p.reply_parameters = tg::reply_parameters{.message_id = msg().message_id};
  p.reply_markup = to_reply_markup(std::move(m));
  return api().send(std::move(p));
}

task<tg::sent_message> context::reply_photo(tg::input_file f, std::optional<std::string> caption) {
  return reply(tg::send_photo{.photo = std::move(f), .caption = std::move(caption)});
}
task<tg::sent_message> context::reply_document(tg::input_file f, std::optional<std::string> caption) {
  return reply(tg::send_document{.document = std::move(f), .caption = std::move(caption)});
}
task<tg::sent_message> context::reply_video(tg::input_file f, std::optional<std::string> caption) {
  return reply(tg::send_video{.video = std::move(f), .caption = std::move(caption)});
}
task<tg::sent_message> context::reply_audio(tg::input_file f, std::optional<std::string> caption) {
  return reply(tg::send_audio{.audio = std::move(f), .caption = std::move(caption)});
}
task<tg::sent_message> context::reply_voice(tg::input_file f, std::optional<std::string> caption) {
  return reply(tg::send_voice{.voice = std::move(f), .caption = std::move(caption)});
}
task<tg::sent_message> context::reply_animation(tg::input_file f, std::optional<std::string> caption) {
  return reply(tg::send_animation{.animation = std::move(f), .caption = std::move(caption)});
}
task<tg::sent_message> context::reply_sticker(tg::input_file f) {
  return reply(tg::send_sticker{.sticker = std::move(f)});
}

task<tg::sent_message> context::copy_to(std::int64_t chat) {
  tg::copy_message p{.chat_id = chat, .from_chat_id = chat_id(), .message_id = msg().message_id};
  auto id = co_await api().copy_message(std::move(p));
  co_return tg::sent_message(api(), chat, id.message_id_);
}

task<void> context::answer(std::string toast, bool alert) {
  auto* q = callback();
  if (!q || answered_) co_return;
  answered_ = true;
  tg::answer_callback_query p{.callback_query_id = q->id};
  if (!toast.empty()) p.text = std::move(toast);
  if (alert) p.show_alert = true;
  co_await api().answer_callback_query(std::move(p));
}

task<void> store_buttons(storage::database& db, const tg::keyboard& kb) {
  for (auto& s : kb.stores()) co_await db.set(s.key, s.record, button_store_ttl);
  kb.mark_stored();
}

task<tg::sent_message> context::reply(std::string text, tg::keyboard kb) {
  if (!kb.stores().empty()) co_await store_buttons(db(), kb);
  co_return co_await reply(std::move(text), markup(kb.build()));
}

task<tg::sent_message> context::quote(std::string text, tg::keyboard kb) {
  if (!kb.stores().empty()) co_await store_buttons(db(), kb);
  co_return co_await quote(std::move(text), markup(kb.build()));
}

task<void> context::edit(std::string text, tg::keyboard kb) {
  if (!kb.stores().empty()) co_await store_buttons(db(), kb);
  co_await edit(std::move(text), std::optional(kb.build()));
}

task<void> context::edit(std::string text, std::optional<tg::inline_keyboard_markup> keyboard) {
  tg::sent_message target(api(), msg());  // lives in this frame while the edit runs
  co_await target.edit_text(std::move(text), std::move(keyboard));
}

namespace {
struct choice {
  std::size_t i = 0;
};
}  // namespace

task<std::size_t> context::choose(std::string question, std::vector<std::string> options) {
  tg::keyboard kb;
  for (std::size_t i = 0; i < options.size(); ++i) kb.row().button(std::move(options[i]), choice{i});
  ask_options<choice> opts;
  opts.keyboard = kb.build();
  co_return (co_await ask<choice>(std::move(question), std::move(opts))).i;
}

std::string context::fsm_key() const { return std::format("fsm:{}:{}", chat_id(), user().id); }

// ---- fsm ----

task<void> fsm::load() {
  if (c_->fsm_) co_return;
  auto key = c_->fsm_key();
  auto raw = co_await c_->db().kv().get(key, {.shard_hint = c_->chat_id()});
  context::fsm_record r;
  if (raw) {
    auto v = json::parse<context::fsm_record>(*raw);
    if (!v) throw storage_error(std::format("fsm record '{}': {}", key, v.error()));
    r = std::move(*v);
  }
  c_->fsm_ = std::move(r);
}

task<void> fsm::save() {
  auto& r = *c_->fsm_;
  if (r.state.empty() && r.data.text.empty()) {
    co_await c_->db().kv().remove(c_->fsm_key(), {.shard_hint = c_->chat_id()});
    co_return;
  }
  co_await c_->db().kv().set(c_->fsm_key(), json::serialize(r), c_->s_->dialog_timeout, {.shard_hint = c_->chat_id()});
}

task<void> fsm::clear() {
  c_->fsm_ = context::fsm_record{};
  co_await c_->db().kv().remove(c_->fsm_key(), {.shard_hint = c_->chat_id()});
}

task<std::string> fsm::current() {
  co_await load();
  co_return c_->fsm_->state;
}

}  // namespace cbot
