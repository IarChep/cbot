// Annotations of bot modules (spec part C): a module is a class marked [[=cbot::module("name")]]
// whose public methods marked cbot::on::* are handlers.
//   struct [[=cbot::module("catalog")]] catalog {
//     [[=cbot::on::command("catalog", "Book catalog")]] cbot::task<> open(cbot::context& c);
//     [[=cbot::on::button]]                              cbot::task<> show(cbot::context& c, open_book b);
//     [[=cbot::on::command("ban"), =cbot::guard<&is_admin>{}]] cbot::task<> ban(cbot::context& c, std::string who);
//   };
// Strings live in fixed_string<N>: an annotation's value must be structural (a const char* is not).
export module cbot.modules.annotations;
import std;
import cbot.tg.api;
import cbot.bot.filters;

export namespace cbot {

template <std::size_t N>
struct fixed_string {
  char v[N]{};
  consteval fixed_string(const char (&s)[N]) { std::copy_n(s, N, v); }
  constexpr std::string_view view() const noexcept { return {v, N - 1}; }
};

template <std::size_t N>
struct module_t {
  fixed_string<N> name;
};
// [[=cbot::module("name")]]: 1..32 characters of [a-z0-9_], unique in the app.
template <std::size_t N>
consteval module_t<N> module(const char (&name)[N]) {
  return {name};
}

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

}  // namespace cbot

export namespace cbot::on {

template <std::size_t N, std::size_t M>
struct command_t {
  fixed_string<N> name;
  fixed_string<M> description;  // "" = not in the Telegram command menu
};
template <std::size_t N>
consteval command_t<N, 1> command(const char (&name)[N]) {
  return {name, ""};
}
template <std::size_t N, std::size_t M>
consteval command_t<N, M> command(const char (&name)[N], const char (&description)[M]) {
  return {name, description};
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
