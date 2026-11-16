export module cbot.bot.context;
import std;
import cbot.error;
import cbot.json;
import cbot.net;
import cbot.tg.api;
import cbot.storage;
export import cbot.storage.database;
export import cbot.bot.i18n;
export import cbot.bot.jobs;
import cbot.bot.update_info;

export namespace cbot {

template <class E>
concept enumeration = std::is_enum_v<E>;

class context;
namespace detail {
struct context_access;
}

// The part of cbot::bot that handlers reach through c.bot(): the class bot itself lives in module
// cbot.app, which depends on this one.
class bot_base {
 public:
  jobs_t jobs;
  i18n texts;
  std::string cancel_command = "cancel";  // ends a dialog (ask) and the FSM state; "" = none

  tg::api& api();
  storage::database& db();       // after start
  const tg::user& me() const;    // after start

 protected:
  bot_base() = default;
  ~bot_base() = default;
  tg::api* api_ = nullptr;
  storage::database* db_ = nullptr;
  std::shared_ptr<const tg::user> me_;
};

// Everything a context reaches; owned by bot / fake_bot.
struct services {
  tg::api& api;
  storage::database* db = nullptr;
  i18n* texts = nullptr;                      // nullptr = built-in texts only
  jobs_t* jobs = nullptr;
  bot_base* owner = nullptr;
  std::chrono::seconds dialog_timeout{600};   // ask() and FSM states; 0 = forever
};

// What reply() can show under a message; keyboard / reply_keyboard / remove_keyboard() convert.
using markup = std::variant<std::monostate, tg::inline_keyboard_markup, tg::reply_keyboard_markup,
                            tg::reply_keyboard_remove, tg::force_reply>;

// Escapes & < > for parse_mode "HTML": c.reply("<b>" + html(name) + "</b>").
std::string html(std::string_view text);

// Conversation state per (chat, user): a current state (any enum value) and a data struct, stored
// as one KV record "fsm:<chat>:<user>" that expires after services::dialog_timeout. The record is
// read at most once per update; every change is one write.
class fsm {
 public:
  template <enumeration E>
  net::task<void> set(E state);
  template <enumeration E, json::serializable T>
  net::task<void> set(E state, const T& data);  // state and data in one write
  template <enumeration E>
  net::task<bool> is(E state);
  net::task<std::string> current();  // "<qualified enum>.<value>", "" = none

  template <json::serializable T>
  net::task<T> data();  // T{} if nothing stored
  template <json::serializable T>
  net::task<void> set_data(const T& value);
  // Read, change with f(T&), write; returns the new value.
  template <json::serializable T, std::invocable<T&> Fn>
  net::task<T> update(Fn f);
  net::task<void> clear();  // state and data

 private:
  friend class context;
  explicit fsm(context& c) : c_(&c) {}
  net::task<void> load();
  net::task<void> save();
  template <json::serializable T>
  T parse_data();

  context* c_;
};

// Everything a handler needs for one update.
class context {
 public:
  context(services& s, tg::update u, std::string raw);
  context(const context&) = delete;
  context& operator=(const context&) = delete;
  ~context();

  const tg::update& update() const noexcept { return upd_; }
  std::string_view raw() const noexcept { return raw_; }  // the update as Telegram sent it
  std::string_view kind() const noexcept { return info_.kind; }  // "message", "callback_query", ...

  bool has_msg() const noexcept { return info_.message != nullptr; }
  bool has_user() const noexcept { return info_.from != nullptr; }
  bool has_chat() const noexcept { return info_.chat != nullptr; }
  // The message (new, edited, channel post, or the one a button sits on), who sent / pressed it and
  // the chat. They throw cbot::error when the update has none; check has_*() in generic code.
  const tg::message& msg() const;
  const tg::user& user() const;
  const tg::chat& chat() const;
  std::int64_t chat_id() const { return chat().id; }
  const tg::callback_query* callback() const noexcept {
    return upd_.callback_query ? &*upd_.callback_query : nullptr;
  }
  std::string_view text() const noexcept;     // message text, else caption; "" for a button press
  std::string_view command() const noexcept { return command_; }  // "ping" for "/ping@me a b"
  std::string_view args() const noexcept { return args_; }        // "a b"

  tg::api& api() noexcept { return s_->api; }
  storage::database& db();     // throws cbot::error("no storage configured")
  bot_base& bot();             // throws cbot::error outside a running bot
  fsm state() { return fsm(*this); }
  services& env() noexcept { return *s_; }

  // --- sending to this chat ---
  net::task<tg::sent_message> reply(std::string text, markup m = {});
  // Anything that returns a Message, chat_id filled in: reply(tg::send_dice{}).
  template <tg::api_params P>
    requires std::same_as<typename P::result_type, tg::message>
  net::task<tg::sent_message> reply(P params) {
    params.chat_id = chat_id();
    return api().send(std::move(params));  // serialized before returning: nothing dangles
  }
  net::task<tg::sent_message> quote(std::string text, markup m = {});  // a reply to this message
  net::task<tg::sent_message> reply_photo(tg::input_file f, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_document(tg::input_file f, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_video(tg::input_file f, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_audio(tg::input_file f, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_voice(tg::input_file f, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_animation(tg::input_file f, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_sticker(tg::input_file f);
  // copyMessage of this message to `chat` (an echo is c.copy_to(c.chat_id())).
  net::task<tg::sent_message> copy_to(std::int64_t chat);
  // Edits the message under the pressed button (or this update's message).
  net::task<void> edit(std::string text, std::optional<tg::inline_keyboard_markup> keyboard = {});
  // Stops a button's spinner (optionally with a toast / alert); done automatically if not called.
  net::task<void> answer(std::string toast = {}, bool alert = false);
  bool answered() const noexcept { return answered_; }

  // Text in the user's language: the bot's texts, then cbot's built-in ones.
  template <class... A>
  std::string tr(std::string_view key, A&&... args) const {
    return texts().tr(language(), key, std::forward<A>(args)...);
  }

  // Per-user / per-chat data: KV "user:<id>:<qualified T>" / "chat:<id>:<qualified T>".
  template <json::serializable T>
  net::task<T> user_data() {
    co_return (co_await db().get<T>(data_key<T>("user", user().id))).value_or(T{});
  }
  template <json::serializable T>
  net::task<void> set_user_data(const T& v) {
    return db().set(data_key<T>("user", user().id), v);
  }
  template <json::serializable T>
  net::task<T> chat_data() {
    co_return (co_await db().get<T>(data_key<T>("chat", chat_id()))).value_or(T{});
  }
  template <json::serializable T>
  net::task<void> set_chat_data(const T& v) {
    return db().set(data_key<T>("chat", chat_id()), v);
  }

  // Values passed from middleware to handlers, one per type.
  template <class T>
  void set(T value) {
    data_.insert_or_assign(std::type_index(typeid(T)), std::any(std::move(value)));
  }
  template <class T>
  T* find() noexcept {
    auto it = data_.find(std::type_index(typeid(T)));
    return it == data_.end() ? nullptr : std::any_cast<T>(&it->second);
  }
  template <class T>
  T& get() {
    if (auto* v = find<T>()) return *v;
    throw cbot::error(std::format("context has no {} (set it in a middleware with c.set(...))", typeid(T).name()));
  }

  net::clock::time_point received = net::clock::now();

 private:
  friend class fsm;
  friend struct detail::context_access;  // router and dispatcher internals
  struct fsm_record {
    std::string state;
    json::raw_json data;
  };

  // Router: parses "/cmd@bot args" once per update.
  void parse_command(std::string_view bot_username);
  // Dispatcher (ask): the next update of a dialog becomes this context's update.
  void replace_update(tg::update u, std::string raw);
  const i18n& texts() const;
  std::string_view language() const noexcept;
  std::string fsm_key() const;
  template <class T>
  static std::string data_key(std::string_view scope, std::int64_t id) {
    if constexpr (std::is_class_v<T> || std::is_enum_v<T>)
      return std::format("{}:{}:{}", scope, id, json::qualified_name<T>());
    else
      return std::format("{}:{}:{}", scope, id, typeid(T).name());
  }

  services* s_;
  tg::update upd_;
  std::string raw_;
  update_info info_;
  std::string command_, args_;
  bool answered_ = false;
  std::optional<fsm_record> fsm_;  // loaded once per update
  std::unordered_map<std::type_index, std::any> data_;
};

namespace detail {
// What the router and the dispatcher do to a context; not for handlers.
struct context_access {
  static void parse_command(context& c, std::string_view bot_username) { c.parse_command(bot_username); }
  static void replace_update(context& c, tg::update u, std::string raw) { c.replace_update(std::move(u), std::move(raw)); }
};
}  // namespace detail

// ---- fsm templates ----

template <json::serializable T>
T fsm::parse_data() {
  auto& text = c_->fsm_->data.text;
  if (text.empty()) return T{};
  auto v = json::parse<T>(text);
  if (!v) throw storage_error(std::format("fsm data: {}", v.error()));
  return std::move(*v);
}

template <enumeration E>
net::task<void> fsm::set(E state) {
  auto key = json::enum_key(state);
  co_await load();
  c_->fsm_->state = std::move(key);
  co_await save();
}

template <enumeration E, json::serializable T>
net::task<void> fsm::set(E state, const T& data) {
  auto key = json::enum_key(state);
  auto text = json::serialize(data);  // before suspending: `data` may be a temporary
  co_await load();
  c_->fsm_->state = std::move(key);
  c_->fsm_->data.text = std::move(text);
  co_await save();
}

template <enumeration E>
net::task<bool> fsm::is(E state) {
  co_return co_await current() == json::enum_key(state);
}

template <json::serializable T>
net::task<T> fsm::data() {
  co_await load();
  co_return parse_data<T>();
}

template <json::serializable T>
net::task<void> fsm::set_data(const T& value) {
  auto text = json::serialize(value);
  co_await load();
  c_->fsm_->data.text = std::move(text);
  co_await save();
}

template <json::serializable T, std::invocable<T&> Fn>
net::task<T> fsm::update(Fn f) {
  co_await load();
  T value = parse_data<T>();
  f(value);
  c_->fsm_->data.text = json::serialize(value);
  co_await save();
  co_return value;
}

}  // namespace cbot
