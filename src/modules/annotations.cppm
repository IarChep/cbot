// Annotations of bot modules (spec part C): a module is a class marked [[=cbot::module("name")]]
// whose public methods marked cbot::on::* are handlers.
//   struct [[=cbot::module("catalog")]] catalog {
//     [[=cbot::on::command("catalog", "Book catalog")]] cbot::task<> open(cbot::context& c);
//     [[=cbot::on::button]]                              cbot::task<> show(cbot::context& c, open_book b);
//     [[=cbot::on::command("ban"), =cbot::guard<&is_admin>{}]] cbot::task<> ban(cbot::context& c, std::string who);
//   };
export module cbot.modules.annotations;
import std;
import cbot.tg.api;
import cbot.bot.filters;
export import cbot.button.annotations;

export namespace cbot {

// (module_t and cbot::module("name") live in cbot.button.annotations: context::tr<P> reads them too)

// [[=cbot::priority(n)]] on a module: its catch-all rules (on::text, on::media, on::update, ...)
// come before those of lower priorities (default 0); equal priorities go by module name.
struct priority {
  int value;
};

// on::middleware(cbot::everywhere), on::error(cbot::everywhere): for every handler of the bot, not
// only the module's own.
struct everywhere_t {};
inline constexpr everywhere_t everywhere{};

// [[=cbot::disabled]] on a module: left out of the app at compile time.
struct disabled_t {};
inline constexpr disabled_t disabled{};

// [[=cbot::service("mailer")]] on a class: a service (spec G.1) — background work in task<> run() and
// methods the modules call; made before the modules, stopped after them; no handlers. One per shard,
// or with [[=cbot::single]] one on shard 0 that the modules reach through cbot::remote<S>&. Its name:
// 1..32 characters of [a-z0-9_], unique among the app's modules and services.
struct service_t {
  const char* name;
};
consteval service_t service(std::string_view name) { return {std::define_static_string(name)}; }
struct single_t {};
inline constexpr single_t single{};

// [[=cbot::guard<&fn>{}]] on a handler or a module: the handler runs only if fn says so. fn is a
// free function bool(const context&) / task<bool>(context&), or a method of the module.
template <auto F>
struct guard {};

// [[=cbot::timeout(10s)]] on a handler: its own limit of active time (spec I.5).
struct timeout_t {
  std::int64_t ms;
};
consteval timeout_t timeout(std::chrono::milliseconds d) { return {d.count()}; }

// [[=cbot::on_interrupted<&shop::quiz_lost>{}]] on a handler that asks: when the bot stopped during
// one of its dialogs, quiz_lost(context&, interrupted_dialog) -> task<> runs at the next start (a
// method of the module, declared before the handler; storage spec 7.4).
template <auto F>
struct on_interrupted {};

// [[=cbot::on_dialog_interrupted]] on a method task<>(context&, interrupted_dialog): the module's
// general hook, for every interrupted dialog with no hook of its own (b.on_dialog_interrupted(h)).
struct on_dialog_interrupted_t {};
inline constexpr on_dialog_interrupted_t on_dialog_interrupted{};

}  // namespace cbot

export namespace cbot::on {

struct command_t {
  const char* name;
  const char* description;  // "" = not in the Telegram command menu
};
consteval command_t command(std::string_view name, std::string_view description = "") {
  return {std::define_static_string(name), std::define_static_string(description)};
}

struct button_t {};
inline constexpr button_t button{};  // f(context&, T): T is the button data type

template <class E>
struct state_t {
  E value;
};
template <class E>
  requires std::is_enum_v<E>
consteval state_t<E> state(E value) {
  return {value};
}

struct text_t {};
inline constexpr text_t text{};

// on::media (any kind) or on::media(media_kind::photo).
struct media_t {
  bool any = true;
  media_kind kind = media_kind::photo;
  consteval media_t operator()(media_kind k) const { return {false, k}; }
};
inline constexpr media_t media{};

struct edited_t {};
inline constexpr edited_t edited{};
struct channel_post_t {};
inline constexpr channel_post_t channel_post{};
struct inline_query_t {};
inline constexpr inline_query_t inline_query{};

// on::update(&tg::update::my_chat_member): any update with that field set.
template <class P>
struct update_t {
  P field;
};
template <class P>
  requires std::is_member_object_pointer_v<P>
consteval update_t<P> update(P field) {
  return {field};
}

// on::middleware: f(context&, next) wraps this module's handlers; on::middleware(cbot::everywhere):
// every handler of the bot (and the answers to ask()), in module order (priority, then name),
// outside the modules' own.
// on::job: f(cbot::job_context&, T) -> task<> runs a persistent job of type T scheduled with
// c.jobs().after(delay, T{...}) (one handler per job type in the bot).
struct job_t {};
inline constexpr job_t job{};

struct middleware_t {
  bool everywhere = false;
  consteval middleware_t operator()(cbot::everywhere_t) const { return {true}; }
};
inline constexpr middleware_t middleware{};
// on::error: f(context&, std::exception_ptr) gets this module's failures; on::error(cbot::everywhere):
// the failures no module's own on::error took (one in the bot).
struct error_t {
  bool everywhere = false;
  consteval error_t operator()(cbot::everywhere_t) const { return {true}; }
};
inline constexpr error_t error{};

}  // namespace cbot::on
