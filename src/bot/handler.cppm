// What module handlers return (a text is sent) and how their command arguments are parsed.
export module cbot.bot.handler;
import std;
import cbot.core;
import cbot.bot.context;

export namespace cbot {

}  // namespace cbot

export namespace cbot::detail {

// Runs `call()` and sends a text result as c.reply(...).
template <class Call>
task<void> deliver(context& c, Call call) {
  using R = decltype(call());
  if constexpr (std::same_as<R, task<void>>) {
    co_await call();
  } else if constexpr (std::is_void_v<R>) {
    call();
  } else {
    std::string text;
    if constexpr (std::same_as<R, task<std::string>>)
      text = co_await call();
    else
      text = std::string(std::string_view(call()));
    if (!text.empty()) co_await c.reply(std::move(text));
  }
}

}  // namespace cbot::detail

// exported: module command handlers (cbot.modules.tables) parse arguments the same way
export namespace cbot::detail {

template <class T> inline constexpr bool is_optional = false;
template <class T> inline constexpr bool is_optional<std::optional<T>> = true;

template <class R>
concept text_result = std::convertible_to<R, std::string_view> && !std::same_as<R, std::nullptr_t>;

template <class R>
concept handler_result = std::same_as<R, task<void>> || std::is_void_v<R> ||
                         std::same_as<R, task<std::string>> || text_result<R>;

inline constexpr std::string_view bad_signature =
    "handler must be callable as (context&) or (context&, args...) and return task<>, void or text";

// Parameter types of a lambda / function object with one non-template operator().
template <class M> struct call_traits;
template <class C, class R, class... A> struct call_traits<R (C::*)(A...)> { using args = std::tuple<A...>; };
template <class C, class R, class... A> struct call_traits<R (C::*)(A...) const> { using args = std::tuple<A...>; };
template <class C, class R, class... A> struct call_traits<R (C::*)(A...) noexcept> { using args = std::tuple<A...>; };
template <class C, class R, class... A> struct call_traits<R (C::*)(A...) const noexcept> { using args = std::tuple<A...>; };

template <class T>
concept command_arg = std::same_as<T, std::string> || std::integral<T> || std::floating_point<T>;
template <class T>
concept command_param = command_arg<T> || (is_optional<T> && command_arg<typename T::value_type>);

std::string_view trim(std::string_view s) {
  auto b = s.find_first_not_of(" \t\n");
  if (b == s.npos) return {};
  return s.substr(b, s.find_last_not_of(" \t\n") - b + 1);
}

std::string_view next_word(std::string_view& rest) {
  rest = trim(rest);
  auto end = rest.find_first_of(" \t\n");
  auto w = rest.substr(0, end);
  rest = end == rest.npos ? std::string_view() : rest.substr(end);
  return w;
}

template <class T>
bool parse_arg(std::string_view& rest, T& out, bool last) {
  if constexpr (is_optional<T>) {
    if (trim(rest).empty()) return true;  // stays nullopt
    typename T::value_type v{};
    if (!parse_arg(rest, v, last)) return false;
    out = std::move(v);
    return true;
  } else if constexpr (std::same_as<T, std::string>) {
    if (last) {  // the last string takes the rest of the line
      out = std::string(trim(rest));
      rest = {};
    } else {
      out = std::string(next_word(rest));
    }
    return !out.empty();
  } else if constexpr (std::same_as<T, bool>) {
    static_assert(false, "command arguments: bool is not supported, use std::string or an integer");
  } else if constexpr (std::integral<T>) {
    auto w = next_word(rest);
    std::int64_t v = 0;
    auto [p, ec] = std::from_chars(w.data(), w.data() + w.size(), v);
    if (w.empty() || ec != std::errc() || p != w.data() + w.size() || !std::in_range<T>(v)) return false;
    out = T(v);
    return true;
  } else {
    auto w = next_word(rest);
    double v = 0;
    auto [p, ec] = std::from_chars(w.data(), w.data() + w.size(), v);
    if (w.empty() || ec != std::errc() || p != w.data() + w.size()) return false;
    out = T(v);
    return true;
  }
}

// A command's arguments as one struct (spec I.1): its fields are parsed in order by the rules of
// parse_args, a [[=cbot::range(lo, hi)]] field is checked, [[=cbot::help("...")]] explains it.
template <class S>
concept command_struct = std::is_class_v<S> && std::is_aggregate_v<S> && !std::same_as<S, std::string> && !is_optional<S>;

template <class S>
consteval auto struct_fields() {
  return std::define_static_array(std::meta::nonstatic_data_members_of(^^S, std::meta::access_context::unchecked()));
}

template <std::meta::info F, class T>
bool in_field_range(const T& v) {
  constexpr auto rs = std::define_static_array(std::meta::annotations_of_with_type(F, ^^cbot::range));
  if constexpr (rs.size() == 0) {
    return true;
  } else {
    constexpr auto r = std::meta::extract<cbot::range>(rs[0]);
    if constexpr (is_optional<T>)
      return !v || (std::cmp_greater_equal(*v, r.lo) && std::cmp_less_equal(*v, r.hi));
    else if constexpr (std::integral<T>)
      return std::cmp_greater_equal(v, r.lo) && std::cmp_less_equal(v, r.hi);
    else
      return true;
  }
}

template <command_struct S>
std::optional<S> parse_struct(std::string_view text) {
  S out{};
  std::string_view rest = text;
  bool ok = true;
  std::size_t i = 0;
  constexpr std::size_t n = struct_fields<S>().size();
  template for (constexpr auto f : struct_fields<S>()) {
    using T = typename[:std::meta::type_of(f):];
    static_assert(command_param<T>, "command argument fields must be integers, double, std::string or std::optional of those");
    if (ok) ok = parse_arg(rest, out.[:f:], i + 1 == n) && in_field_range<f>(out.[:f:]);
    ++i;
  }
  if (!ok || !trim(rest).empty()) return std::nullopt;
  return out;
}

// Char by char: a std::string made from a define_static_string pointer is not a constant
// expression under -fsanitize=undefined.
consteval std::string chars(std::string_view s) {
  std::string r;
  for (char c : s) r += c;
  return r;
}

// "<who> [hours] [reason]"
template <command_struct S>
consteval std::string struct_params_text() {
  std::string out;
  for (auto f : std::meta::nonstatic_data_members_of(^^S, std::meta::access_context::unchecked())) {
    auto t = std::meta::dealias(std::meta::remove_cv(std::meta::type_of(f)));
    bool opt = std::meta::has_template_arguments(t) && std::meta::template_of(t) == std::meta::template_of(^^std::optional<int>);
    if (!out.empty()) out += ' ';
    out += (opt ? "[" : "<") + chars(std::meta::identifier_of(f)) + (opt ? "]" : ">");
  }
  return out;
}

// "\nwho — who to ban\n..." for the fields with [[=cbot::help]]
template <command_struct S>
consteval std::string struct_help_text() {
  std::string out;
  for (auto f : std::meta::nonstatic_data_members_of(^^S, std::meta::access_context::unchecked())) {
    auto hs = std::meta::annotations_of_with_type(f, ^^cbot::help_t);
    if (!hs.empty())
      out += "\n" + chars(std::meta::identifier_of(f)) + " — " + chars(std::meta::extract<cbot::help_t>(hs[0]).text);
  }
  return out;
}

template <command_struct S>
std::string struct_params() {
  constexpr std::string_view v = std::define_static_string(struct_params_text<S>());
  return std::string(v);
}
template <command_struct S>
std::string struct_help() {
  constexpr std::string_view v = std::define_static_string(struct_help_text<S>());
  return std::string(v);
}

template <class... A>
std::optional<std::tuple<A...>> parse_args(std::string_view text) {
  std::tuple<A...> out;
  std::string_view rest = text;
  bool ok = [&]<std::size_t... I>(std::index_sequence<I...>) {
    return (parse_arg(rest, std::get<I>(out), I + 1 == sizeof...(A)) && ...);
  }(std::index_sequence_for<A...>{});
  if (!ok || !trim(rest).empty()) return std::nullopt;  // missing, malformed or extra words
  return out;
}

}  // namespace cbot::detail
