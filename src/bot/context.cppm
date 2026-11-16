export module cbot.bot.context;
import std;
import cbot.error;
import cbot.json;
import cbot.net;
import cbot.tg.api;
import cbot.storage;

export namespace cbot::bot {

class context;

// Conversation state per (chat, user), aiogram/PTB style: a current state (any enum value) and a
// data struct (any reflectable type). Kept in the key-value store, so it survives restarts with
// SQLite. State key format: "<enum>.<value>", e.g. "signup.age".
class fsm {
 public:
  // Conversations left unfinished expire after this long (0 = never); per-call override in set().
  static inline std::chrono::seconds default_ttl{0};

  // Sets the state; it (and the data) expire `ttl` after this call (default: default_ttl).
  template <class E>
    requires std::is_enum_v<E>
  net::task<void> set(E state, std::optional<std::chrono::seconds> ttl = std::nullopt);
  net::task<void> clear();                  // state and data
  net::task<std::string> current();         // "" = no state
  template <class E>
    requires std::is_enum_v<E>
  net::task<bool> is(E state);

  template <class T>
  net::task<T> data();                      // T{} if nothing stored
  template <class T>
  net::task<void> set_data(const T& value);
  // Load, modify with f(T&), store; returns the new value.
  template <class T, class F>
  net::task<T> update(F f);

 private:
  friend class context;
  struct record {
    std::string state;
    json::raw_json data;
    std::int64_t expires = 0;  // unix seconds; 0 = never
  };
  static std::int64_t unix_now();
  explicit fsm(context& c) : c_(&c) {}
  net::task<record> load();
  net::task<void> save(record r);

  context* c_;
};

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

  // --- shortcuts ---
  std::string_view text() const noexcept;               // message text, else caption, else ""
  const tg::user* user() const noexcept;                // who sent it / pressed the button
  std::optional<std::int64_t> chat_id() const noexcept;

  tg::api& api() noexcept { return *api_; }
  storage::kv_store& kv();        // throws cbot::error if no KV store is configured
  storage::sql_database& sql();   // throws cbot::error if no SQL database is configured
  bool has_kv() const noexcept { return kv_ != nullptr; }

  // Sends text to this chat.
  net::task<tg::sent_message> reply(std::string text, std::optional<tg::inline_keyboard_markup> keyboard = {});
  // Any Bot API method: co_await c(tg::send_dice{.chat_id = *c.chat_id()}) (same as c.api()(...)).
  template <tg::api_params P>
  net::task<typename P::result_type> operator()(const P& params) {
    return (*api_)(params);
  }
  // Sends anything that returns a Message to this chat; chat_id is filled in:
  // reply(tg::send_photo{.photo = f}).
  template <tg::api_params P>
    requires std::same_as<typename P::result_type, tg::message>
  net::task<tg::sent_message> reply(P params) {
    params.chat_id = require_chat();
    return api_->send(params);  // serialized before returning: nothing dangles
  }
  net::task<tg::sent_message> reply_photo(tg::input_file photo, std::optional<std::string> caption = {});
  net::task<tg::sent_message> reply_document(tg::input_file document, std::optional<std::string> caption = {});

  // Callback queries: stop the button's spinner (optionally with a toast / alert). The router
  // answers automatically if a handler did not.
  net::task<void> answer(std::string text = {}, bool alert = false);
  bool answered() const noexcept { return answered_; }
  // Edits the message under the pressed button (or this update's message).
  net::task<void> edit(std::string text, std::optional<tg::inline_keyboard_markup> keyboard = {});

  // Conversation state of this chat + user (needs a KV store).
  fsm state() { return fsm(*this); }

  net::clock::time_point received = net::clock::now();

 private:
  friend class fsm;
  std::int64_t require_chat() const;
  std::string fsm_key() const;

  tg::api* api_;
  tg::update upd_;
  std::string raw_;
  std::string args_;
  storage::kv_store* kv_;
  storage::sql_database* sql_;
  bool answered_ = false;

 public:
  std::optional<std::string> state_cache;  // filled by fsm calls; read by the router's state rules
};

// ---- fsm templates ----

template <class E>
  requires std::is_enum_v<E>
net::task<void> fsm::set(E state, std::optional<std::chrono::seconds> ttl) {
  auto r = co_await load();
  r.state = json::enum_key(state);
  auto t = ttl.value_or(default_ttl);
  r.expires = t.count() > 0 ? unix_now() + t.count() : 0;
  co_await save(std::move(r));
}

template <class E>
  requires std::is_enum_v<E>
net::task<bool> fsm::is(E state) {
  co_return co_await current() == json::enum_key(state);
}

template <class T>
net::task<T> fsm::data() {
  auto r = co_await load();
  if (r.data.text.empty()) co_return T{};
  auto v = json::parse<T>(r.data.text);
  if (!v) throw storage_error(std::format("fsm data: {}", v.error()));
  co_return std::move(*v);
}

template <class T>
net::task<void> fsm::set_data(const T& value) {
  auto text = json::serialize(value);  // before suspending: `value` may be a temporary
  auto r = co_await load();
  r.data.text = std::move(text);
  co_await save(std::move(r));
}

template <class T, class F>
net::task<T> fsm::update(F f) {
  auto r = co_await load();
  T value{};
  if (!r.data.text.empty()) {
    auto v = json::parse<T>(r.data.text);
    if (!v) throw storage_error(std::format("fsm data: {}", v.error()));
    value = std::move(*v);
  }
  f(value);
  r.data.text = json::serialize(value);
  co_await save(std::move(r));
  co_return value;
}

}  // namespace cbot::bot
