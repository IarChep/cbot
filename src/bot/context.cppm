export module cbot.bot.context;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.tg.api;
import cbot.storage;
export import cbot.storage.database;
export import cbot.storage.collection;
export import cbot.manager;  // c.manager<T>()
import cbot.storage.roles;
import cbot.storage.providers.builtin;
export import cbot.bot.i18n;
export import cbot.bot.jobs;
export import cbot.button;  // typed button data (ask<T>, keyboard::button)
import cbot.bot.update_info;

export namespace cbot {

template <class E>
concept enumeration = std::is_enum_v<E>;

class context;
namespace detail {
struct context_access;

// The FSM record of one (chat, user): a state and a data struct.
struct fsm_record {
  std::string state;
  json::raw_json data;
};

template <class P>
struct member_of;
template <class T, class C>
struct member_of<T C::*> {
  using type = C;
};

// std::string from a define_static_string pointer, char by char (constant under UBSan too).
consteval std::string text_chars(std::string_view s) {
  std::string r;
  for (char c : s) r += c;
  return r;
}

// The translation key of a texts field (spec I.2): "<module>.<field>" when the struct sits in a
// [[=cbot::module]] class, else "<struct>.<field>".
consteval std::string_view text_key_of(std::meta::info field) {
  auto texts_type = std::meta::parent_of(field);
  auto owner = std::meta::parent_of(texts_type);
  std::string prefix = text_chars(std::meta::identifier_of(texts_type));
  if (std::meta::is_type(owner))
    if (auto a = std::meta::annotations_of_with_type(owner, ^^cbot::module_t); !a.empty())
      prefix = text_chars(std::meta::extract<cbot::module_t>(a[0]).name);
  return std::define_static_string(prefix + "." + text_chars(std::meta::identifier_of(field)));
}

template <auto P>
consteval std::string_view text_key() {
  using T = typename member_of<decltype(P)>::type;
  std::string_view key;
  template for (constexpr auto m :
                std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) {
    if constexpr (std::same_as<decltype(&[:m:]), decltype(P)>)
      if (&[:m:] == P) key = text_key_of(m);
  }
  return key;
}

// The first argument of c.tr(&texts::title, args...): made at compile time from the member pointer,
// with the default text checked against the arguments, as std::format_string checks its string.
template <class... A>
struct text_ref {
  std::string_view key;   // "<module>.<field>"
  std::string_view text;  // the default (English) text
  template <class T, class F>
  consteval text_ref(F T::* p) {
    template for (constexpr auto m :
                  std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) {
      if constexpr (std::same_as<decltype(&[:m:]), F T::*>)
        if (&[:m:] == p) key = text_key_of(m);
    }
    text = T{}.*p;
    (void)std::format_string<A...>(text);  // a text that does not take these arguments: a compile error
  }
};
}  // namespace detail

// A dialog in progress, as stored (collection "dialogs": (chat, user) -> dialog_mark): written at a
// handler's first ask(), deleted when the dialog ends by itself. One left over at start was cut off
// by the bot stopping (storage spec 7.4): ask() does not survive a restart.
struct dialog_mark {
  // The dialog's name: its command ("signup"), its module handler ("shop::quiz"), the name given by
  // c.dialog_id("order"), else "<lambda>". It picks the hook at start.
  std::string name;
  std::int64_t started_unix_ms = 0;  // the first ask()
};

// What on_dialog_interrupted gets: a dialog the previous run of the bot left unfinished.
struct interrupted_dialog {
  std::int64_t chat = 0, user = 0;
  std::string name;  // as in dialog_mark
  std::chrono::sys_time<std::chrono::milliseconds> started{};
};

// The name of a dialog of a rule that is not a command (on_text, on_callback, ...):
//   b.on_dialog_interrupted(cbot::dialog_name("order"), hook);  and in the handler c.dialog_id("order")
struct dialog_name {
  std::string id;
};

// Thrown into a handler waiting in ask() when the dialog ends without an answer. Not an error:
// uncaught, it just ends the handler (on_error is not called).
struct dialog_cancelled : error {
  enum class why { command, timeout, shutdown } reason;
  explicit dialog_cancelled(why w)
      : error(w == why::command ? "dialog cancelled by a command"
              : w == why::timeout ? "dialog timed out"
                                  : "dialog cancelled: the bot is stopping"),
        reason(w) {}
};

// A handler ran longer than its limit of active time (spec I.5): it was stopped, and on_error gets
// this. Time waiting in ask() does not count.
struct handler_timeout : error {
  inline handler_timeout() : error("the handler ran out of time") {}
};

// How ask() waits for the next update of its (chat, user); implemented by the dispatcher.
class dialog_hooks {
 public:
  virtual task<void> next_update() = 0;  // the context now shows it; throws dialog_cancelled
  virtual void set_time_limit(std::chrono::milliseconds limit) = 0;  // from now on, active time only

 protected:
  ~dialog_hooks() = default;
};

template <class T>
struct ask_options {
  std::function<bool(const T&)> check = {};  // between(1, 150), not_empty(), or your own
  std::string retry = {};                    // sent on a wrong answer; empty = tr("cbot.retry")
  std::variant<std::monostate, tg::inline_keyboard_markup, tg::reply_keyboard_markup, tg::reply_keyboard_remove,
               tg::force_reply>
      keyboard = {};                          // shown with the question
};

// Checks for ask_options::check.
inline constexpr auto between = [](auto lo, auto hi) {
  return [lo, hi](const auto& v) { return lo <= v && v <= hi; };
};
inline constexpr auto not_empty = [] { return [](const auto& v) { return !v.empty(); }; };

// The library's own data on one shard (storage spec 5.1): collections, each overridable in the
// config ("collections": role, table or key prefix, TTL, schema) or replaced by a type of the
// user's with [[=cbot::collection_impl("fsm")]].
struct bot_data {
  storage::collection<std::pair<std::int64_t, std::int64_t>, detail::fsm_record>* fsm = nullptr;  // (chat, user)
  storage::collection<std::pair<std::string, std::int64_t>, json::raw_json>* user_data = nullptr;  // (type, user)
  storage::collection<std::pair<std::string, std::int64_t>, json::raw_json>* chat_data = nullptr;  // (type, chat)
  storage::collection<std::string, std::string>* buttons = nullptr;  // stored button data (spec D.5)
  job_store* jobs = nullptr;                                         // persistent jobs
  storage::collection<std::pair<std::int64_t, std::int64_t>, dialog_mark>* dialogs = nullptr;  // (chat, user)
};
// Opens them on the calling shard: fsm expires after `dialog_timeout` (0: never), buttons after 30
// days, unless the config's collections say otherwise.
task<bot_data> open_bot_data(storage::collections& cols, std::chrono::seconds dialog_timeout);

// The runtime's per-shard parts (api, storage, managers, getMe) the library reaches: the runtime lives in module
// cbot.app, which depends on this one.
class bot_base {
 public:
  jobs_t jobs;
  i18n texts;
  std::string cancel_command = "cancel";  // ends a dialog (ask) and the FSM state; "" = none

  tg::api& api();                // the calling shard's
  storage::database& db();       // the calling shard's default role; after start
  bot_data& data();              // the calling shard's library collections; after start
  // The calling shard's manager of entity T (jobs, on_startup); after start.
  template <entity_type T>
  inline cbot::manager<T>& manager() {
    auto i = shard_id();
    if (i >= managers_.size() || !managers_[i]) throw cbot::error("b.manager<T>() is there once the bot runs");
    return managers_[i]->template get<T>();
  }
  const tg::user& me() const;    // after start

 protected:
  bot_base() = default;
  ~bot_base() = default;
  std::vector<tg::api*> api_;           // per shard, set while the bot runs
  std::vector<storage::database*> db_;  // per shard
  std::vector<bot_data*> data_;         // per shard
  std::vector<manager_set*> managers_;  // per shard
  std::shared_ptr<const tg::user> me_;
};


// Everything a context reaches; owned by bot / fake_bot.
struct services {
  tg::api& api;
  storage::database* db = nullptr;            // the default role's
  manager_set* managers = nullptr;            // c.manager<T>()
  storage::shard_storage* storage = nullptr;  // every role: c.db("cache")
  bot_data* data = nullptr;                   // fsm, user and chat data, buttons, jobs
  i18n* texts = nullptr;                      // nullptr = built-in texts only
  jobs_t* jobs = nullptr;
  bot_base* owner = nullptr;
  std::chrono::seconds dialog_timeout{600};   // ask(); 0 = forever. The FSM's TTL is set when storage opens
                                              // (config dialog_timeout_s, or collections.fsm.ttl_s)
  std::string cancel_command = "cancel";      // ends a running ask(); "" = only other commands do
  void* modules = nullptr;                    // this shard's module instances (cbot::app), for the router
  std::chrono::milliseconds handler_timeout{60'000};  // active time of one handler; 0 = no limit
};

// What a module's on::job handler gets (a job has no chat and no user): this shard's API, storage,
// managers and scheduler.
class job_context {
 public:
  inline explicit job_context(services& s) noexcept : s_(&s) {}
  inline tg::api& api() noexcept { return s_->api; }
  inline storage::database& db() {
    if (!s_->db) throw cbot::error("job_context::db(): the bot has no storage");
    return *s_->db;
  }
  template <entity_type E>
  inline cbot::manager<E>& manager() {
    if (!s_->managers) throw cbot::error("job_context::manager<E>(): the bot has no storage");
    return s_->managers->template get<E>();
  }
  inline jobs_t& jobs() {
    if (!s_->jobs) throw cbot::error("job_context::jobs(): no scheduler here");
    return *s_->jobs;
  }
  inline std::size_t shard() const noexcept { return shard_id(); }

 private:
  services* s_;
};

// What reply() can show under a message; keyboard / reply_keyboard / remove_keyboard() convert.
using markup = std::variant<std::monostate, tg::inline_keyboard_markup, tg::reply_keyboard_markup,
                            tg::reply_keyboard_remove, tg::force_reply>;

// Writes the records of a keyboard's buttons whose data did not fit (spec D.5) and marks it ready
// to send; context::reply/quote/edit do it themselves. For keyboards sent another way (jobs, api()):
// store_buttons(b.data(), kb).
task<void> store_buttons(bot_data& data, const tg::keyboard& kb);

// Escapes & < > for parse_mode "HTML": c.reply("<b>" + html(name) + "</b>").
std::string html(std::string_view text);

// Conversation state per (chat, user): a current state (any enum value) and a data struct, stored
// as one record of the collection "fsm" that expires after services::dialog_timeout. The record is
// read at most once per update; every change is one write.
class fsm {
 public:
  template <enumeration E>
  task<void> set(E state);
  template <enumeration E, json::serializable T>
  task<void> set(E state, const T& data);  // state and data in one write
  template <enumeration E>
  task<bool> is(E state);
  task<std::string> current();  // "<qualified enum>.<value>", "" = none

  template <json::serializable T>
  task<T> data();  // T{} if nothing stored
  template <json::serializable T>
  task<void> set_data(const T& value);
  // Read, change with f(T&), write; returns the new value.
  template <json::serializable T, std::invocable<T&> Fn>
  task<T> update(Fn f);
  task<void> clear();  // state and data

 private:
  friend class context;
  inline explicit fsm(context& c) : c_(&c) {}
  task<void> load();
  task<void> save();
  template <json::serializable T>
  T parse_data();

  context* c_;
};

// Everything a handler needs for one update.
class context {
 public:
  context(services& s, tg::update u, std::string raw);
  // A context without an update, for a chat and a user (the on_dialog_interrupted hook): reply(),
  // state(), user_data() work; msg() and the update's fields do not.
  context(services& s, std::int64_t chat, std::int64_t user);
  context(const context&) = delete;
  context& operator=(const context&) = delete;
  ~context();

  inline const tg::update& update() const noexcept { return upd_.back(); }
  inline std::string_view raw() const noexcept { return raw_; }  // the update as Telegram sent it
  inline std::string_view kind() const noexcept { return info_.kind; }  // "message", "callback_query", ...

  inline bool has_msg() const noexcept { return info_.message != nullptr; }
  inline bool has_user() const noexcept { return info_.from != nullptr; }
  inline bool has_chat() const noexcept { return info_.chat != nullptr; }
  // The message (new, edited, channel post, or the one a button sits on), who sent / pressed it and
  // the chat. They throw cbot::error when the update has none; check has_*() in generic code.
  const tg::message& msg() const;
  const tg::user& user() const;
  const tg::chat& chat() const;
  inline std::int64_t chat_id() const { return chat().id; }
  inline const tg::callback_query* callback() const noexcept {
    return upd_.back().callback_query ? &*upd_.back().callback_query : nullptr;
  }
  std::string_view text() const noexcept;     // message text, else caption; "" for a button press
  inline std::string_view command() const noexcept { return command_; }  // "ping" for "/ping@me a b"
  inline std::string_view args() const noexcept { return args_; }        // "a b"
  // The rule the router chose: the command ("signup"), a module's method ("shop::quiz"), else "<lambda>".
  inline std::string_view handler_name() const noexcept { return handler_; }
  // Names this handler's dialog for its own on_dialog_interrupted hook, before the first ask():
  // `id` must be declared by b.on_dialog_interrupted(cbot::dialog_name(id), ...) (std::logic_error
  // otherwise, and after the first ask()). Commands and module handlers are named already.
  void dialog_id(std::string_view id);
  // The name a dialog of this handler is stored under: dialog_id's, else handler_name().
  inline std::string_view current_dialog() const noexcept { return dialog_id_.empty() ? handler_ : std::string_view(dialog_id_); }

  inline tg::api& api() noexcept { return s_->api; }
  storage::database& db() pre(s_->db != nullptr);  // the bot (or fake_bot) has storage
  // A storage role by name ("cache", "persistent", or one of the config's); an unknown one throws
  // storage_error (invalid) naming the configured roles.
  storage::database& db(std::string_view role);
  // The role bound to provider type P in code: every call a direct call into P (spec 4.5). The
  // role's URL must name P (config_error otherwise).
  template <fixed_name N, class P>
  inline storage::static_database<P>& db() {
    return storage_of().template bound<P>(N.view());
  }
  // Runs f(db) once with the role's facade of its actual provider type: f is instantiated for every
  // built-in provider (storage::builtin_providers), the type is chosen once, and every call inside
  // is direct; a provider outside that set (a user's) gets the config facade (storage::database&).
  // f(auto& db) -> task<void>.
  template <class F>
  inline task<void> with_db(std::string_view role, F f) {
    co_await with_db_in(role, f, storage::builtin_providers{});
  }
  const tg::user& me();        // the bot itself (getMe); cbot::error outside a running bot
  // This shard's manager of entity T (spec F; made on first use).
  template <entity_type T>
  inline cbot::manager<T>& manager() {
    if (!s_->managers) throw cbot::error("c.manager<T>() needs a running bot (or testing::fake_bot)");
    return s_->managers->template get<T>();
  }
  inline fsm state() { return fsm(*this); }
  inline services& env() noexcept { return *s_; }
  // This shard's scheduler: co_await c.jobs().after(10min, reminder{c.chat_id(), "tea"}).
  inline jobs_t& jobs() {
    if (!s_->jobs) throw cbot::error("c.jobs(): no scheduler here");
    return *s_->jobs;
  }

  // --- sending to this chat ---
  task<tg::sent_message> reply(std::string text, markup m = {});
  // Same; button data stored on the server (spec D.5) is written first.
  task<tg::sent_message> reply(std::string text, tg::keyboard kb);
  // Anything that returns a Message, chat_id filled in: reply(tg::send_dice{}).
  template <tg::api_params P>
    requires std::same_as<typename P::result_type, tg::message>
  inline task<tg::sent_message> reply(P params) {
    params.chat_id = chat_id();
    return api().send(std::move(params));  // serialized before returning: nothing dangles
  }
  task<tg::sent_message> quote(std::string text, markup m = {});  // a reply to this message
  task<tg::sent_message> quote(std::string text, tg::keyboard kb);
  task<tg::sent_message> reply_photo(tg::input_file f, std::optional<std::string> caption = {});
  task<tg::sent_message> reply_document(tg::input_file f, std::optional<std::string> caption = {});
  task<tg::sent_message> reply_video(tg::input_file f, std::optional<std::string> caption = {});
  task<tg::sent_message> reply_audio(tg::input_file f, std::optional<std::string> caption = {});
  task<tg::sent_message> reply_voice(tg::input_file f, std::optional<std::string> caption = {});
  task<tg::sent_message> reply_animation(tg::input_file f, std::optional<std::string> caption = {});
  task<tg::sent_message> reply_sticker(tg::input_file f);
  // copyMessage of this message to `chat` (an echo is c.copy_to(c.chat_id())).
  task<tg::sent_message> copy_to(std::int64_t chat);
  // Edits the message under the pressed button (or this update's message).
  task<void> edit(std::string text, std::optional<tg::inline_keyboard_markup> keyboard = {});
  task<void> edit(std::string text, tg::keyboard kb);
  // Stops a button's spinner (optionally with a toast / alert); done automatically if not called.
  task<void> answer(std::string toast = {}, bool alert = false);
  inline bool answered() const noexcept { return answered_; }
  // This handler's limit of active time, counted from now (instead of config handler_timeout_s).
  inline void set_time_limit(std::chrono::milliseconds limit) {
    if (dialog_) dialog_->set_time_limit(limit);
  }

  // --- dialogs: the handler waits for the user's next message (or button press) ---
  // T: std::string (text), integers / double (the whole text parsed), tg::message (any message), or a
  // button data struct (keyboard::button(text, T{...}); the press is answered). A wrong answer gets
  // `retry` and the question stays open. Afterwards c.msg() / c.text() show the answer; references
  // taken earlier stay valid. /cancel (bot_base::cancel_command), another registered command or
  // services::dialog_timeout throw dialog_cancelled into the handler.
  template <class T = std::string>
  task<T> ask(std::string question, ask_options<T> opts = {});
  // Inline buttons, one per option; the index of the pressed one.
  task<std::size_t> choose(std::string question, std::vector<std::string> options);

  // Text in the user's language: the bot's texts, then cbot's built-in ones.
  template <class... A>
  inline std::string tr(std::string_view key, A&&... args) const {
    return texts().tr(language(), key, std::forward<A>(args)...);
  }
  // A module text (spec I.2): c.tr(&texts::title, n). The field's default value is the English text
  // and is checked against the arguments at compile time; a translation under the key
  // "<module>.<field>" is used when the user's language has one (checked at start).
  template <class... A>
  inline std::string tr(detail::text_ref<std::type_identity_t<A>...> k, A&&... args) const {
    if (auto t = texts().find(language(), k.key)) {
      try {
        return std::vformat(*t, std::make_format_args(args...));
      } catch (const std::format_error&) {  // checked at start; a broken one must not break the handler
      }
    }
    return std::vformat(k.text, std::make_format_args(args...));
  }

  // Per-user / per-chat data: collections "user_data" / "chat_data", key (qualified T, id).
  template <json::serializable T>
  inline task<T> user_data() {
    co_return data_of<T>(co_await own_data().user_data->get({type_key<T>(), user().id}));
  }
  template <json::serializable T>
  inline task<void> set_user_data(const T& v) {
    (void)co_await own_data().user_data->put({type_key<T>(), user().id}, json::raw_json{json::serialize(v)});
  }
  template <json::serializable T>
  inline task<T> chat_data() {
    co_return data_of<T>(co_await own_data().chat_data->get({type_key<T>(), chat_id()}));
  }
  template <json::serializable T>
  inline task<void> set_chat_data(const T& v) {
    (void)co_await own_data().chat_data->put({type_key<T>(), chat_id()}, json::raw_json{json::serialize(v)});
  }

  // Values passed from middleware to handlers, one per type.
  template <class T>
  inline void set(T value) {
    data_.insert_or_assign(std::type_index(typeid(T)), std::any(std::move(value)));
  }
  template <class T>
  inline T* find() noexcept {
    auto it = data_.find(std::type_index(typeid(T)));
    return it == data_.end() ? nullptr : std::any_cast<T>(&it->second);
  }
  template <class T>
  inline T& get() {
    if (auto* v = find<T>()) return *v;
    throw cbot::error(std::format("context has no {} (set it in a middleware with c.set(...))", typeid(T).name()));
  }

  clock::time_point received = cbot::now();

 private:
  friend class fsm;
  friend struct detail::context_access;  // router and dispatcher internals

  // Router: parses "/cmd@bot args" once per update.
  void parse_command(std::string_view bot_username);
  // Dispatcher (ask): the next update of a dialog becomes this context's update.
  void replace_update(tg::update u, std::string raw);
  const i18n& texts() const;
  std::string_view language() const noexcept;
  bot_data& own_data();  // throws cbot::error without storage
  storage::shard_storage& storage_of();  // throws cbot::error without storage
  template <class F, class... P>
  inline task<void> with_db_in(std::string_view role, F& f, storage::type_list<P...>) {
    co_await with_db_step<F, P...>(role, storage_of().role(role), f);
  }
  template <class F>
  inline task<void> with_db_step(std::string_view role, storage::role_handle&, F& f) {
    co_await f(db(role));  // a provider outside the closed set: the config binding
  }
  template <class F, class P, class... R>
  inline task<void> with_db_step(std::string_view role, storage::role_handle& h, F& f) {
    if (h.as<P>())
      co_await f(storage_of().template bound<P>(role));
    else
      co_await with_db_step<F, R...>(role, h, f);
  }
  template <class T>
  inline static std::string type_key() {
    if constexpr (std::is_class_v<T> || std::is_enum_v<T>)
      return std::string(json::qualified_name<T>());
    else
      return typeid(T).name();
  }
  template <class T>
  inline static T data_of(const std::optional<json::raw_json>& r) {
    if (!r) return T{};
    auto v = json::parse<T>(r->text);
    if (!v) throw storage_error(storage_errc::invalid, std::format("{} data: {}", type_key<T>(), v.error()));
    return std::move(*v);
  }

  template <class T>
  std::optional<T> answer_of();

  services* s_;
  std::deque<tg::update> upd_;  // a dialog's updates: references into earlier ones stay valid
  std::string raw_;
  update_info info_;
  std::string command_, args_;
  bool answered_ = false;
  std::optional<detail::fsm_record> fsm_;  // loaded once per update
  std::unordered_map<std::type_index, std::any> data_;
  dialog_hooks* dialog_ = nullptr;
  std::string_view handler_ = "<lambda>";  // static text, or a key of the router's command map
  std::string dialog_id_;                  // c.dialog_id
  const std::set<std::string, std::less<>>* named_dialogs_ = nullptr;  // the router's dialog_name ids
  bool asked_ = false;                     // ask() was called
  std::unique_ptr<std::pair<tg::chat, tg::user>> origin_;  // a context without an update: its chat and user
};

namespace detail {
// What the router and the dispatcher do to a context; not for handlers.
struct context_access {
  inline static void parse_command(context& c, std::string_view bot_username) { c.parse_command(bot_username); }
  inline static void replace_update(context& c, tg::update u, std::string raw) { c.replace_update(std::move(u), std::move(raw)); }
  inline static void set_dialog(context& c, dialog_hooks* d) { c.dialog_ = d; }
  inline static void set_answered(context& c, bool a) { c.answered_ = a; }
  inline static void set_handler(context& c, std::string_view name, const std::set<std::string, std::less<>>* named) {
    c.handler_ = name;
    c.named_dialogs_ = named;
  }
};
}  // namespace detail

// ---- ask ----

template <class T>
std::optional<T> context::answer_of() {
  auto& u = upd_.back();
  if constexpr (std::same_as<T, tg::message>) {
    if (u.message) return *u.message;
    return std::nullopt;
  } else if constexpr (std::same_as<T, std::string>) {
    if (u.message && u.message->text) return *u.message->text;
    return std::nullopt;
  } else if constexpr (std::integral<T> || std::floating_point<T>) {
    if (!u.message || !u.message->text) return std::nullopt;
    std::string_view t = *u.message->text;
    auto b = t.find_first_not_of(" \n");
    if (b == t.npos) return std::nullopt;
    t = t.substr(b, t.find_last_not_of(" \n") - b + 1);
    T v{};
    auto [p, ec] = std::from_chars(t.data(), t.data() + t.size(), v);
    if (ec != std::errc() || p != t.data() + t.size()) return std::nullopt;
    return v;
  } else {
    static_assert(button_data<T>, "ask<T>: T must be std::string, a number, tg::message or a button data struct");
    if (!u.callback_query) return std::nullopt;
    return decode_button<T>(u.callback_query->data.value_or("")).value;
  }
}

template <class T>
task<T> context::ask(std::string question, ask_options<T> opts) {
  if (!has_chat() || !has_user()) throw cbot::error("ask needs a chat and a user");
  if (!dialog_) throw cbot::error("ask needs a running bot (or testing::fake_bot)");
  asked_ = true;
  // waiting for a person inside db.tx would hold a connection and its locks for minutes (spec 7.2)
  if (co_await detail::inside_transaction())
    throw std::logic_error("ask() inside a transaction or a manager's update: collect the answers first, then write");
  co_await reply(std::move(question), std::move(opts.keyboard));
  for (;;) {
    co_await dialog_->next_update();
    auto v = answer_of<T>();
    if (callback() && v) co_await answer();
    if (v && (!opts.check || opts.check(*v))) co_return std::move(*v);
    co_await reply(opts.retry.empty() ? tr("cbot.retry") : opts.retry);
  }
}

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
task<void> fsm::set(E state) {
  auto key = json::enum_key(state);
  co_await load();
  c_->fsm_->state = std::move(key);
  co_await save();
}

template <enumeration E, json::serializable T>
task<void> fsm::set(E state, const T& data) {
  auto key = json::enum_key(state);
  auto text = json::serialize(data);  // before suspending: `data` may be a temporary
  co_await load();
  c_->fsm_->state = std::move(key);
  c_->fsm_->data.text = std::move(text);
  co_await save();
}

template <enumeration E>
task<bool> fsm::is(E state) {
  co_return co_await current() == json::enum_key(state);
}

template <json::serializable T>
task<T> fsm::data() {
  co_await load();
  co_return parse_data<T>();
}

template <json::serializable T>
task<void> fsm::set_data(const T& value) {
  auto text = json::serialize(value);
  co_await load();
  c_->fsm_->data.text = std::move(text);
  co_await save();
}

template <json::serializable T, std::invocable<T&> Fn>
task<T> fsm::update(Fn f) {
  co_await load();
  T value = parse_data<T>();
  f(value);
  c_->fsm_->data.text = json::serialize(value);
  co_await save();
  co_return value;
}

}  // namespace cbot
