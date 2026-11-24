// Handler signatures: what the router accepts and how command arguments are parsed.
export module cbot.bot.handler;
import std;
import cbot.core;
import cbot.bot.context;

export namespace cbot {

// A rule's handler. Copyable: every shard runs its own copy of the router (spec C.6), so a
// callable with move-only state is not a handler.
class handler {
 public:
  handler() = default;
  template <class F>
    requires(!std::same_as<std::decay_t<F>, handler>) && std::copy_constructible<std::decay_t<F>> &&
            std::is_invocable_r_v<task<void>, std::decay_t<F>&, context&>
  handler(F&& f) : f_(std::forward<F>(f)) {}

  task<void> operator()(context& c) { return f_(c); }
  explicit operator bool() const noexcept { return bool(f_); }

 private:
  std::copyable_function<task<void>(context&)> f_;
};

}  // namespace cbot

export namespace cbot::detail {

inline constexpr std::string_view not_copyable =
    "handlers must be copyable: every shard runs its own copy (capture shared state via cbot::shared<T>)";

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

// "<seconds> <text>" from the lambda's parameter names (after context&); "[page]" for optionals.
template <class Fn>
std::string param_list() {
  std::string out;
  std::size_t i = 0;
  template for (constexpr auto p : std::define_static_array(std::meta::parameters_of(^^Fn::operator()))) {
    if (i > 0) {
      using P = [:std::meta::type_of(p):];
      using T = std::remove_cvref_t<P>;
      // an unnamed parameter is shown as arg1, arg2, ...
      std::string name = std::format("arg{}", i);
      if constexpr (std::meta::has_identifier(p)) name = std::meta::identifier_of(p);
      if (!out.empty()) out += ' ';
      out += is_optional<T> ? std::format("[{}]", name) : std::format("<{}>", name);
    }
    ++i;
  }
  return out;
}

template <class Fn, class Args>
struct command_call;
template <class Fn, class Ctx, class... A>
struct command_call<Fn, std::tuple<Ctx, A...>> {
  static_assert(std::same_as<Ctx, context&>, bad_signature);
  static_assert((command_param<std::remove_cvref_t<A>> && ...),
                "command arguments must be integers, double, std::string or std::optional of those");
  using parsed = std::tuple<std::remove_cvref_t<A>...>;
  static std::optional<parsed> parse(std::string_view text) { return parse_args<std::remove_cvref_t<A>...>(text); }
};

}  // namespace cbot::detail

export namespace cbot {

// (context&) -> task<> | void | text | task<text>; a non-empty text is sent with c.reply.
template <class Fn>
handler make_handler(Fn f) {
  static_assert(std::copy_constructible<Fn>, detail::not_copyable);
  if constexpr (std::invocable<Fn&, context&>) {
    using R = std::invoke_result_t<Fn&, context&>;
    static_assert(detail::handler_result<R>, detail::bad_signature);
    if constexpr (std::same_as<R, task<void>>)
      return handler(std::move(f));
    else
      return [f = std::move(f)](context& c) mutable -> task<void> {
        co_await detail::deliver(c, [&] { return f(c); });
      };
  } else {
    static_assert(false, detail::bad_signature);
  }
}

// "/remind <seconds> <text>" for (context&, int seconds, std::string text).
template <class Fn>
std::string usage_of(std::string_view name) {
  return std::format("/{} {}", name, detail::param_list<Fn>());
}

// (context&) as make_handler, or (context&, A...) with arguments parsed from the command text:
// integers, double, std::string (the last one takes the rest of the line), std::optional<...> at
// the end. When they do not parse, the handler is not called and the user gets c.tr("cbot.usage").
template <class Fn>
handler make_command_handler(std::string_view name, Fn f) {
  static_assert(std::copy_constructible<Fn>, detail::not_copyable);
  if constexpr (std::invocable<Fn&, context&>) {
    return make_handler(std::move(f));
  } else {
    static_assert(requires { &Fn::operator(); }, detail::bad_signature);
    using call = detail::command_call<Fn, typename detail::call_traits<decltype(&Fn::operator())>::args>;
    return [f = std::move(f), name = std::string(name)](context& c) mutable -> task<void> {
      auto parsed = call::parse(c.args());
      if (!parsed) {
        co_await c.reply(c.tr("cbot.usage", name, detail::param_list<Fn>()));
        co_return;
      }
      co_await detail::deliver(c, [&] { return std::apply([&](auto&... a) { return f(c, std::move(a)...); }, *parsed); });
    };
  }
}

}  // namespace cbot
