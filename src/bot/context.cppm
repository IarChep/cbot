export module cbot.bot.context;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.storage;

export namespace cbot::bot {

// Everything a handler needs for one update.
class context {
 public:
  context(tg::api& api, tg::update u, std::string raw, storage::kv_store* kv = nullptr,
          storage::sql_database* sql = nullptr)
      : api_(&api), upd_(std::move(u)), raw_(std::move(raw)), kv_(kv), sql_(sql) {}

  const tg::update& upd() const noexcept { return upd_; }
  // The message this update is about (new, edited, channel post, or the one a button sits on).
  const tg::message* msg() const noexcept;
  const tg::callback_query* callback() const noexcept { return upd_.callback_query ? &*upd_.callback_query : nullptr; }
  // The update exactly as Telegram sent it, for fields cbot does not type.
  std::string_view raw() const noexcept { return raw_; }
  // Text after the command ("/ping a b" -> "a b"); set by the router.
  std::string_view args() const noexcept { return args_; }
  void set_args(std::string a) { args_ = std::move(a); }

  tg::api& api() noexcept { return *api_; }
  storage::kv_store& kv();        // throws cbot::error if no KV store is configured
  storage::sql_database& sql();   // throws cbot::error if no SQL database is configured

  // Sends text to the chat of msg().
  net::task<tg::sent_message> reply(std::string text, std::optional<tg::inline_keyboard_markup> keyboard = {});

  net::clock::time_point received = net::clock::now();

 private:
  tg::api* api_;
  tg::update upd_;
  std::string raw_;
  std::string args_;
  storage::kv_store* kv_;
  storage::sql_database* sql_;
};

}  // namespace cbot::bot
