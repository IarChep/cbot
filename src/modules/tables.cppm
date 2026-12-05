// The dispatch tables of cbot::app (spec C.6): made at compile time from the modules' annotated
// methods. Each entry holds a generated function that takes this shard's module instance and calls
// the method directly; guards are a second generated function, so a refused rule lets selection
// go on, as a filter of the simple API does. Commands, button types and states are unique across
// modules (a compile error naming both).
export module cbot.modules.tables;
import std;
import cbot.core;
import cbot.log;
import cbot.json;
import cbot.button;
import cbot.tg.api;
import cbot.bot.router;
export import cbot.modules.inject;

namespace cbot::modules::detail {

using std::meta::info;

struct handler_info {
  info module;
  info method;
  kind k;
  std::uint32_t index;  // the module's index in the app
  info annotation;
};

consteval std::vector<handler_info> handlers_of(std::span<const info> list) {
  std::vector<handler_info> out;
  for (std::uint32_t i = 0; i < list.size(); ++i)
    for (auto f : std::meta::members_of(list[i], std::meta::access_context::unchecked()))
      if (std::meta::is_function(f))
        if (auto ons = on_of(f); !ons.empty()) out.push_back({list[i], f, kind_of(ons[0]), i, ons[0]});
  return out;
}

// The module's own on::middleware / on::error (not the `everywhere` ones), or ^^void.
consteval info method_of_kind(info m, kind k) {
  for (auto f : std::meta::members_of(m, std::meta::access_context::unchecked()))
    if (std::meta::is_function(f))
      if (auto ons = on_of(f); !ons.empty() && kind_of(ons[0]) == k && !is_everywhere(ons[0])) return f;
  return ^^void;
}

struct everywhere_info {
  std::uint32_t module;  // index in the rule-ordered module list
  info method;
};
// The modules' on::middleware(everywhere) or on::error(everywhere), in module order.
consteval std::vector<everywhere_info> everywhere_of(std::span<const info> list, kind k) {
  std::vector<everywhere_info> out;
  for (std::size_t i = 0; i < list.size(); ++i)
    for (auto f : std::meta::members_of(list[i], std::meta::access_context::unchecked()))
      if (std::meta::is_function(f))
        if (auto ons = on_of(f); !ons.empty() && kind_of(ons[0]) == k && is_everywhere(ons[0]))
          out.push_back({std::uint32_t(i), f});
  return out;
}


// [[=cbot::timeout(d)]] on a handler, in ms; -1 = none.
consteval std::int64_t timeout_of(info f) {
  auto a = std::meta::annotations_of_with_type(f, ^^cbot::timeout_t);
  return a.empty() ? -1 : std::meta::extract<cbot::timeout_t>(a[0]).ms;
}

consteval std::vector<info> all_guards(info m, info f) {
  auto g = guards_of(m);
  for (auto x : guards_of(f)) g.push_back(x);
  return g;
}

consteval std::string param_list(info f) {
  std::string out;
  auto ps = std::meta::parameters_of(f);
  for (std::size_t i = 1; i < ps.size(); ++i) {
    std::string name = std::meta::has_identifier(ps[i]) ? std::string(std::meta::identifier_of(ps[i])) : "arg";
    auto t = plain(std::meta::remove_reference(std::meta::type_of(ps[i])));
    bool opt = is_spec_of(t, std::meta::template_of(^^std::optional<int>));
    out += (out.empty() ? "" : " ") + (opt ? "[" + name + "]" : "<" + name + ">");
  }
  return out;
}

template <class Set, class M>
M& self(void* s) {
  return *static_cast<Set*>(s)->template get<M>();
}

template <auto P>
bool update_has(const context& c) {
  return (c.update().*P).has_value();
}
inline bool new_message(const context& c) { return c.update().message.has_value(); }
inline bool new_text(const context& c) {
  return c.update().message.has_value() && c.has_msg() && !c.callback() && c.msg().text.has_value();
}
inline bool new_media(const context& c) {
  return c.update().message.has_value() && c.has_msg() && !c.callback() && cbot::kind_of(c.msg()).has_value();
}
template <media_kind K>
bool new_media_of(const context& c) {
  return c.update().message.has_value() && c.has_msg() && !c.callback() && cbot::kind_of(c.msg()) == K;
}
inline bool edited(const context& c) { return c.update().edited_message.has_value(); }
inline bool channel_post(const context& c) { return c.update().channel_post.has_value(); }
inline bool inline_query(const context& c) { return c.update().inline_query.has_value(); }

// The guards of the module and of the method, in that order: all must pass. (Recursion by index,
// not `template for` over reflections: those would become variables of the coroutine frame, and a
// reflection cannot live at run time.)
template <class M, info F, std::size_t I>
task<bool> guards_from(M& m, context& c) {
  if constexpr (I == all_guards(^^M, F).size()) {
    co_return true;
  } else {
    constexpr auto f = [:std::meta::template_arguments_of(plain(std::meta::type_of(all_guards(^^M, F)[I])))[0]:];
    bool ok;
    if constexpr (std::is_member_function_pointer_v<decltype(f)>) {
      if constexpr (std::same_as<decltype((m.*f)(c)), task<bool>>)
        ok = co_await (m.*f)(c);
      else
        ok = (m.*f)(c);
    } else {
      if constexpr (std::same_as<decltype(f(c)), task<bool>>)
        ok = co_await f(c);
      else
        ok = f(c);
    }
    if (!ok) co_return false;
    co_return co_await guards_from<M, F, I + 1>(m, c);
  }
}

template <class Set, class M, info F>
task<bool> check(void* s, context& c) {
  return guards_from<M, F, 0>(self<Set, M>(s), c);
}

// Every guard returns bool (none is a task): checked without a coroutine.
template <class M, info F>
consteval bool sync_guards() {
  for (auto g : all_guards(^^M, F)) {
    auto t = plain(std::meta::type_of(std::meta::template_arguments_of(plain(std::meta::type_of(g)))[0]));
    if (t == dealias(^^free_async_guard) || t == dealias(^^async_method_guard<M>)) return false;
  }
  return true;
}

template <class M, info F, std::size_t I>
bool sync_guard(M& m, const context& c) {
  constexpr auto f = [:std::meta::template_arguments_of(plain(std::meta::type_of(all_guards(^^M, F)[I])))[0]:];
  if constexpr (std::is_member_function_pointer_v<decltype(f)>)
    return (m.*f)(c);
  else
    return f(c);
}

template <class Set, class M, info F>
bool sync_check(void* s, const context& c) {
  M& m = self<Set, M>(s);
  return [&]<std::size_t... I>(std::index_sequence<I...>) {
    return (sync_guard<M, F, I>(m, c) && ...);
  }(std::make_index_sequence<all_guards(^^M, F).size()>());
}

template <info F>
consteval bool struct_args() {
  if constexpr (std::meta::parameters_of(F).size() == 2) {
    using A = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(F)[1]):]>;
    return cbot::detail::command_struct<A>;
  } else {
    return false;
  }
}

// A command's parameters and its fields' help lines, as in the usage text.
template <info F>
std::pair<std::string, std::string> usage_of() {
  if constexpr (struct_args<F>()) {
    using A = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(F)[1]):]>;
    return {cbot::detail::struct_params<A>(), cbot::detail::struct_help<A>()};
  } else {
    constexpr std::string_view params = std::define_static_string(param_list(F));
    return {std::string(params), {}};
  }
}

template <class M, info F, std::size_t... I>
task<void> command_body(M& m, context& c, std::index_sequence<I...>) {
  auto parsed = [&] {
    if constexpr (struct_args<F>()) {
      using A = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(F)[1]):]>;
      auto s = cbot::detail::parse_struct<A>(c.args());
      return s ? std::optional<std::tuple<A>>(std::move(*s)) : std::nullopt;
    } else {
      return cbot::detail::parse_args<std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(F)[I + 1]):]>...>(
          c.args());
    }
  }();
  if (!parsed) {
    auto [params, help] = usage_of<F>();
    co_await c.reply(c.tr("cbot.usage", c.command(), params) + help);
    co_return;
  }
  co_await cbot::detail::deliver(c, [&] { return std::apply([&](auto&... a) { return m.[:F:](c, std::move(a)...); }, *parsed); });
}

template <class M, info F, kind K>
task<void> body(M& m, context& c) {
  if constexpr (K == kind::command && std::meta::parameters_of(F).size() > 1) {
    co_await command_body<M, F>(m, c, std::make_index_sequence<std::meta::parameters_of(F).size() - 1>());
  } else if constexpr (K == kind::button) {
    using T = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(F)[1]):]>;
    auto* stored = c.find<cbot::detail::stored_record>();
    auto d = stored ? decode_stored<T>(stored->text) : decode_button<T>(c.callback()->data.value_or(""));
    if (d.status == button_status::stale) {  // pressed under an older schema of T
      log::info("out-of-date button for {}", json::qualified_name<T>());
      co_await c.answer(c.tr("cbot.button_stale"));
      co_return;
    }
    if (!d.value) {
      log::warn("rejected button data for {}", json::qualified_name<T>());
      co_return;
    }
    co_await cbot::detail::deliver(c, [&] { return m.[:F:](c, std::move(*d.value)); });
  } else {
    co_await cbot::detail::deliver(c, [&] { return m.[:F:](c); });
  }
}

// A module's on::middleware(everywhere) / on::error(everywhere), called by the router for every handler.
template <class Set, class M, info F>
task<void> call_everywhere_mw(void* s, context& c, next n) {
  return self<Set, M>(s).[:F:](c, std::move(n));
}
template <class Set, class M, info F>
task<void> call_everywhere_error(void* s, context& c, std::exception_ptr e) {
  return self<Set, M>(s).[:F:](c, std::move(e));
}

// One handler: the module's on::middleware around it, the module's on::error after a failure.
template <class Set, class M, info F, kind K>
task<void> call(void* s, context& c) {
  M& m = self<Set, M>(s);
  if constexpr (timeout_of(F) >= 0) c.set_time_limit(std::chrono::milliseconds(timeout_of(F)));
  // (no local constexpr info: a reflection variable cannot live in a function that runs)
  constexpr bool has_mw = method_of_kind(^^M, kind::middleware) != ^^void;
  constexpr bool has_error = method_of_kind(^^M, kind::error) != ^^void;
  std::exception_ptr failed;
  try {
    if constexpr (has_mw) {
      std::copyable_function<task<void>(context&, next)> around = [&m](context& x, next n) {
        return m.[:method_of_kind(^^M, kind::middleware):](x, n);
      };
      co_await next::around(c, around, [&m, &c] { return body<M, F, K>(m, c); });
    } else {
      co_await body<M, F, K>(m, c);
    }
  } catch (const dialog_cancelled&) {
    throw;  // not a failure
  } catch (...) {
    if constexpr (!has_error) throw;
    failed = std::current_exception();
  }
  if constexpr (has_error)
    if (failed) co_await m.[:method_of_kind(^^M, kind::error):](c, failed);
}

template <class Set, class M, info F>
task<void> call_interrupted(void* s, context& c, interrupted_dialog d) {
  co_await self<Set, M>(s).[:F:](c, std::move(d));
}

template <class Set, class M, auto F>
task<void> call_own_interrupted(void* s, context& c, interrupted_dialog d) {
  co_await (self<Set, M>(s).*F)(c, std::move(d));
}

struct hook_info {
  info module;
  info method;  // the hook: a method marked on_dialog_interrupted, or the F of on_interrupted<F>
  std::uint32_t index;
  const char* dialog;  // a handler's own hook: the handler's name ("shop::quiz"); else ""
};

consteval std::vector<hook_info> interrupted_hooks_of(std::span<const info> list) {
  std::vector<hook_info> out;
  for (std::uint32_t i = 0; i < list.size(); ++i)
    for (auto f : std::meta::members_of(list[i], std::meta::access_context::unchecked())) {
      if (!std::meta::is_function(f)) continue;
      if (!std::meta::annotations_of_with_type(f, ^^cbot::on_dialog_interrupted_t).empty())
        out.push_back({list[i], f, i, std::define_static_string("")});
      for (auto a : own_interrupted_of(f)) {
        auto name = str(module_name_of(list[i])) + "::" + std::string(std::meta::identifier_of(f));
        out.push_back({list[i], std::meta::template_arguments_of(plain(std::meta::type_of(a)))[0], i,
                       std::define_static_string(name)});
      }
    }
  return out;
}

template <class Set, handler_info H>
consteval module_rules::entry make_entry() {
  using M = [:H.module:];
  module_rules::entry e{};
  e.module = H.index;
  // (a frameless call that returns the body's task measured slower: bench_modules, plan 4b task 17)
  e.call = &call<Set, M, H.method, H.k>;
  if constexpr (!all_guards(H.module, H.method).empty()) {
    if constexpr (sync_guards<M, H.method>())
      e.sync_check = &sync_check<Set, M, H.method>;
    else
      e.check = &check<Set, M, H.method>;
  }
  e.what = std::define_static_string(str(module_name<M>()) + "::" + std::string(std::meta::identifier_of(H.method)));
  if constexpr (H.k == kind::command) {
    auto a = std::meta::extract<cbot::on::command_t>(H.annotation);
    e.key = a.name;
    e.description = a.description;
    if constexpr (struct_args<H.method>()) {
      using A = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(H.method)[1]):]>;
      e.usage = std::define_static_string(cbot::detail::struct_params_text<A>());
      e.usage_help = std::define_static_string(cbot::detail::struct_help_text<A>());
    } else {
      e.usage = std::define_static_string(param_list(H.method));
    }
  } else if constexpr (H.k == kind::button) {
    using T = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(H.method)[1]):]>;
    e.button = button_tag<T>().id;
    e.button_check = button_tag<T>().check;
  } else if constexpr (H.k == kind::state) {
    using A = [:plain(std::meta::type_of(H.annotation)):];
    constexpr auto v = std::meta::extract<A>(H.annotation).value;
    e.key = std::define_static_string(str(json::qualified_name<std::remove_cv_t<decltype(v)>>()) + "." +
                                      str(json::enum_name(v)));
    e.match = &new_message;
  } else if constexpr (H.k == kind::text) {
    e.match = &new_text;
  } else if constexpr (H.k == kind::media) {
    constexpr auto a = std::meta::extract<cbot::on::media_t>(H.annotation);
    if constexpr (a.any)
      e.match = &new_media;
    else
      e.match = &new_media_of<a.kind>;
  } else if constexpr (H.k == kind::edited) {
    e.match = &edited;
  } else if constexpr (H.k == kind::channel_post) {
    e.match = &channel_post;
  } else if constexpr (H.k == kind::inline_query) {
    e.match = &inline_query;
  } else if constexpr (H.k == kind::update) {
    using A = [:plain(std::meta::type_of(H.annotation)):];
    e.match = &update_has<std::meta::extract<A>(H.annotation).field>;
  }
  return e;
}

consteval bool is_rule(kind k) { return k != kind::middleware && k != kind::error && k != kind::job; }
consteval bool keyed(kind k) { return k == kind::command || k == kind::button || k == kind::state; }

}  // namespace cbot::modules::detail

export namespace cbot::modules {

using cbot::detail::text_key;

struct texts_report {
  std::vector<std::string> errors;   // "ru: cat.title: placeholders {0} instead of {0, 1}"
  std::vector<std::string> missing;  // "de: cat.empty"
};

// The modules' texts (spec I.2) against the loaded translations: a translation must use the same
// placeholders as the default text; missing ones are listed apart (a warning, not an error).
template <auto... Roots>
texts_report check_texts(const i18n& tr) {
  texts_report r;
  auto set = [](const std::optional<std::vector<std::size_t>>& v) {
    if (!v) return std::string("(not a format string)");
    std::string s = "{";
    for (std::size_t i = 0; i < v->size(); ++i) s += (i ? ", " : "") + std::to_string((*v)[i]);
    return s + "}";
  };
  auto langs = tr.languages();
  template for (constexpr auto m : scan<Roots...>()) {
    using M = typename[:m:];
    if constexpr (requires { typename M::texts; }) {
      using T = typename M::texts;
      template for (constexpr auto f :
                    std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) {
        constexpr std::string_view key = text_key<&[:f:]>();
        constexpr std::string_view def = T{}.[:f:];
        auto want = format_arguments(def);
        auto have = tr.translations(key);
        for (auto& [lang, text] : have)
          if (auto got = format_arguments(text); got != want)
            r.errors.push_back(std::format("{}: {}: placeholders {} instead of {}", lang, key, set(got), set(want)));
        for (auto& lang : langs)
          if (std::ranges::none_of(have, [&](auto& h) { return h.first == lang; }))
            r.missing.push_back(std::format("{}: {}", lang, key));
      }
    }
  }
  return r;
}

template <auto... Roots>
struct tables {
  using set_type = shard_set<Roots...>;
  static constexpr std::span<const std::meta::info> list = scan<Roots...>();
  static constexpr auto handlers = std::define_static_array(detail::handlers_of(list));

  template <kind K>
  static consteval std::size_t count_of() {
    std::size_t n = 0;
    for (auto& h : handlers) n += h.k == K;
    return n;
  }
  static consteval std::size_t count_others() {
    std::size_t n = 0;
    for (auto& h : handlers) n += detail::is_rule(h.k) && !detail::keyed(h.k);
    return n;
  }

  template <kind K, std::size_t N>
  static constexpr std::array<module_rules::entry, N> keyed_entries() {
    std::array<module_rules::entry, N> a{};
    std::size_t j = 0;
    template for (constexpr auto h : handlers) {
      if constexpr (h.k == K) a[j++] = detail::make_entry<set_type, h>();
    }
    if constexpr (K == kind::button)
      std::ranges::sort(a, {}, &module_rules::entry::button);
    else
      std::ranges::sort(a, {}, &module_rules::entry::key);
    return a;
  }

  static constexpr auto commands = keyed_entries<kind::command, count_of<kind::command>()>();
  static constexpr auto buttons = keyed_entries<kind::button, count_of<kind::button>()>();
  static constexpr auto states = keyed_entries<kind::state, count_of<kind::state>()>();
  static constexpr auto others = [] {
    std::array<module_rules::entry, count_others()> a{};
    std::size_t j = 0;
    template for (constexpr auto h : handlers) {
      if constexpr (detail::is_rule(h.k) && !detail::keyed(h.k)) a[j++] = detail::make_entry<set_type, h>();
    }
    return a;
  }();
  static constexpr auto names = [] {
    std::array<std::string_view, list.size()> a{};
    for (std::size_t i = 0; i < list.size(); ++i) a[i] = module_name_of(list[i]);
    return a;
  }();

  static constexpr auto error_list = std::define_static_array(detail::everywhere_of(list, kind::error));

  // Two modules with one command, button type or state: the first such pair.
  static constexpr std::string_view clash = []() -> std::string_view {
    auto dup = [](std::string_view what, const module_rules::entry& a, const module_rules::entry& b) {
      return detail::str(what) + " is handled by two modules: " + detail::str(a.what) + " and " + detail::str(b.what);
    };
    for (std::size_t i = 1; i < commands.size(); ++i)
      if (commands[i].key == commands[i - 1].key)
        return std::define_static_string(dup("command '" + detail::str(commands[i].key) + "'", commands[i - 1], commands[i]));
    for (std::size_t i = 1; i < buttons.size(); ++i)
      if (buttons[i].button == buttons[i - 1].button)
        return std::define_static_string(dup("a button type id", buttons[i - 1], buttons[i]));
    for (std::size_t i = 1; i < states.size(); ++i)
      if (states[i].key == states[i - 1].key)
        return std::define_static_string(dup("state '" + detail::str(states[i].key) + "'", states[i - 1], states[i]));
    for (std::size_t a = 0; a < handlers.size(); ++a)
      for (std::size_t b = a + 1; b < handlers.size(); ++b)
        if (handlers[a].k == kind::job && handlers[b].k == kind::job &&
            detail::plain(std::meta::remove_reference(std::meta::type_of(std::meta::parameters_of(handlers[a].method)[1]))) ==
                detail::plain(std::meta::remove_reference(std::meta::type_of(std::meta::parameters_of(handlers[b].method)[1]))))
          return std::define_static_string("job type '" +
                                           std::string(std::meta::display_string_of(std::meta::type_of(std::meta::parameters_of(handlers[a].method)[1]))) +
                                           "' has two on::job handlers: " + detail::str(names[handlers[a].index]) + " and " +
                                           detail::str(names[handlers[b].index]));
    if (error_list.size() > 1)
      return std::define_static_string("on::error(cbot::everywhere) in two modules: " + detail::str(names[error_list[0].module]) +
                                       " and " + detail::str(names[error_list[1].module]) + " (one for the whole bot)");
    return std::string_view();
  }();

  static bool enabled(void* s, std::uint32_t i) { return static_cast<set_type*>(s)->enabled(i); }

  static constexpr auto hooks = std::define_static_array(detail::interrupted_hooks_of(list));
  static constexpr auto interrupted = [] {
    std::array<module_rules::interrupted_entry, hooks.size()> a{};
    [[maybe_unused]] std::size_t j = 0;  // unused when no module has a hook
    template for (constexpr auto h : hooks) {
      if constexpr (std::string_view(h.dialog).empty())
        a[j++] = {h.index, &detail::call_interrupted<set_type, typename[:h.module:], h.method>, ""};
      else
        a[j++] = {h.index, &detail::call_own_interrupted<set_type, typename[:h.module:], ([:h.method:])>, h.dialog};
    }
    return a;
  }();

  static constexpr auto mw_list = std::define_static_array(detail::everywhere_of(list, kind::middleware));
  static constexpr auto middleware = [] {
    std::array<module_rules::everywhere_mw, mw_list.size()> a{};
    [[maybe_unused]] std::size_t j = 0;
    template for (constexpr auto e : mw_list) {
      a[j++] = {e.module, &detail::call_everywhere_mw<set_type, typename[:list[e.module]:], e.method>};
    }
    return a;
  }();
  static constexpr module_rules::error_fn everywhere_error = [] -> module_rules::error_fn {
    if constexpr (error_list.empty())
      return nullptr;
    else
      return &detail::call_everywhere_error<set_type, typename[:list[error_list[0].module]:], error_list[0].method>;
  }();

  static constexpr module_rules rules{commands, buttons, states, others, names, &enabled, interrupted, middleware,
                                      everywhere_error, error_list.empty() ? 0u : error_list[0].module};
};

}  // namespace cbot::modules
