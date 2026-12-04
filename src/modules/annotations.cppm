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

// [[=cbot::disabled]] on a module: left out of the app at compile time.
struct disabled_t {};
inline constexpr disabled_t disabled{};

// [[=cbot::guard<&fn>{}]] on a handler or a module: the handler runs only if fn says so. fn is a
// free function bool(const context&) / task<bool>(context&), or a method of the module.
template <auto F>
struct guard {};

// [[=cbot::timeout(10s)]] on a handler: its own limit of active time (spec I.5).
struct timeout_t {
  std::int64_t ms;
};
consteval timeout_t timeout(std::chrono::milliseconds d) { return {d.count()}; }

// [[=cbot::on_dialog_interrupted]] on a method task<>(context&, interrupted_dialog): run at start
// for every dialog the previous run left unfinished, as b.on_dialog_interrupted(...) (spec 7.4).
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

struct middleware_t {};
inline constexpr middleware_t middleware{};  // f(context&, next): wraps this module's handlers
struct error_t {};
inline constexpr error_t error{};  // f(context&, std::exception_ptr): this module's failures

}  // namespace cbot::on
