// The rules of a bot module (spec C.3), checked at compile time. rules_error<M>() names the module,
// the handler and the rule ("" = M is a correct module):
//   module 'catalog': handler 'show': on::button handler takes (context&, T), got (context&, int, int)
export module cbot.modules.rules;
import std;
import cbot.core;
import cbot.button;
import cbot.bot.router;
export import cbot.modules.annotations;

export namespace cbot::modules {

enum class kind { command, button, state, text, media, edited, channel_post, inline_query, update, middleware, error, job };

}  // namespace cbot::modules

export namespace cbot::modules::detail {

using std::meta::info;

// std::string from a define_static_string pointer, char by char: under -fsanitize=undefined GCC
// keeps null-pointer checks, and std::string(ptr) then compares such a pointer with 0, which is not
// a constant expression (probe lib/tools/probes/phase4b/ubsan_consteval.cpp).
consteval std::string str(std::string_view s) {
  std::string r;
  for (char c : s) r += c;
  return r;
}

consteval info plain(info t) { return std::meta::dealias(std::meta::remove_cv(t)); }

consteval bool is_spec_of(info t, info tmpl) {
  t = plain(t);
  return std::meta::has_template_arguments(t) && std::meta::template_of(t) == tmpl;
}

consteval bool is_on(info a) {
  auto t = plain(std::meta::type_of(a));
  auto where = std::meta::has_template_arguments(t) ? std::meta::template_of(t) : t;
  return std::meta::parent_of(where) == ^^cbot::on;
}

consteval std::vector<info> on_of(info m) {
  std::vector<info> out;
  for (auto a : std::meta::annotations_of(m))
    if (is_on(a)) out.push_back(a);
  return out;
}

consteval std::vector<info> guards_of(info m) {
  std::vector<info> out;
  for (auto a : std::meta::annotations_of(m))
    if (is_spec_of(std::meta::type_of(a), ^^cbot::guard)) out.push_back(a);
  return out;
}

consteval kind kind_of(info a) {
  auto t = plain(std::meta::type_of(a));
  if (t == ^^cbot::on::command_t) return kind::command;
  if (is_spec_of(t, ^^cbot::on::state_t)) return kind::state;
  if (is_spec_of(t, ^^cbot::on::update_t)) return kind::update;
  if (t == ^^cbot::on::button_t) return kind::button;
  if (t == ^^cbot::on::text_t) return kind::text;
  if (t == ^^cbot::on::media_t) return kind::media;
  if (t == ^^cbot::on::edited_t) return kind::edited;
  if (t == ^^cbot::on::channel_post_t) return kind::channel_post;
  if (t == ^^cbot::on::inline_query_t) return kind::inline_query;
  if (t == ^^cbot::on::middleware_t) return kind::middleware;
  if (t == ^^cbot::on::job_t) return kind::job;
  return kind::error;
}

// on::middleware(everywhere) / on::error(everywhere): for every handler of the bot.
consteval bool is_everywhere(info a) {
  auto t = plain(std::meta::type_of(a));
  if (t == ^^cbot::on::middleware_t) return std::meta::extract<cbot::on::middleware_t>(a).everywhere;
  if (t == ^^cbot::on::error_t) return std::meta::extract<cbot::on::error_t>(a).everywhere;
  return false;
}

consteval std::string_view kind_name(kind k) {
  constexpr std::array names{"on::command", "on::button", "on::state", "on::text", "on::media", "on::edited",
                             "on::channel_post", "on::inline_query", "on::update", "on::middleware", "on::error", "on::job"};
  return names[std::size_t(k)];
}

consteval std::string type_name(info t) {
  if (t == ^^cbot::context&) return "context&";
  if (t == ^^cbot::next) return "next";
  return std::string(std::meta::display_string_of(t));
}

consteval std::string signature(info m) {
  std::string s = "(";
  bool first = true;
  for (auto p : std::meta::parameters_of(m)) {
    if (!first) s += ", ";
    first = false;
    s += type_name(std::meta::type_of(p));
  }
  return s + ")";
}

consteval bool command_param(info t) {
  t = plain(std::meta::remove_reference(t));
  if (is_spec_of(t, std::meta::template_of(^^std::optional<int>))) t = plain(std::meta::template_arguments_of(t)[0]);
  if (t == ^^bool) return false;
  return std::meta::is_integral_type(t) || std::meta::is_floating_point_type(t) || t == std::meta::dealias(^^std::string);
}

consteval bool text_result(info r) {
  return (r != ^^decltype(nullptr)) && std::meta::is_convertible_type(r, ^^std::string_view);
}

// A guard's function: free bool(const context&) / task<bool>(context&), or such a method of M.
using free_guard = bool (*)(const cbot::context&);
using free_async_guard = cbot::task<bool> (*)(cbot::context&);
template <class M>
using const_method_guard = bool (M::*)(const cbot::context&) const;
template <class M>
using method_guard = bool (M::*)(const cbot::context&);
template <class M>
using async_method_guard = cbot::task<bool> (M::*)(cbot::context&);

template <class M>
using interrupted_method = cbot::task<void> (M::*)(cbot::context&, cbot::interrupted_dialog);

// The on_interrupted<&f> annotations of a handler.
consteval std::vector<info> own_interrupted_of(info m) {
  std::vector<info> out;
  for (auto a : std::meta::annotations_of(m))
    if (is_spec_of(std::meta::type_of(a), ^^cbot::on_interrupted)) out.push_back(a);
  return out;
}

template <class M>
consteval bool good_own_interrupted(info a) {
  auto f = std::meta::template_arguments_of(plain(std::meta::type_of(a)))[0];
  return plain(std::meta::type_of(f)) == dealias(^^interrupted_method<M>);
}

template <class M>
consteval bool good_guard(info g) {
  auto f = std::meta::template_arguments_of(plain(std::meta::type_of(g)))[0];
  auto t = plain(std::meta::type_of(f));
  return t == dealias(^^free_guard) || t == dealias(^^free_async_guard) || t == dealias(^^const_method_guard<M>) ||
         t == dealias(^^method_guard<M>) || t == dealias(^^async_method_guard<M>);
}

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// The name of a module class ("" if it is not marked [[=cbot::module("name")]]).
consteval std::string_view module_name_of(std::meta::info cls) {
  auto a = std::meta::annotations_of_with_type(cls, ^^cbot::module_t);
  return a.empty() ? std::string_view() : std::string_view(std::meta::extract<cbot::module_t>(a[0]).name);
}
template <class M>
consteval std::string_view module_name() {
  return module_name_of(^^M);
}

template <class M>
consteval std::string rules_error_of() {
  using namespace std::meta;
  using detail::info;
  std::string name = detail::str(module_name<M>());
  if (name.empty())
    return "class '" + std::string(display_string_of(^^M)) + "' is not a module: mark it [[=cbot::module(\"name\")]]";
  std::string pre = "module '" + name + "': ";
  if (name.size() > 32 || !std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
      }))
    return pre + "the name must be 1..32 characters of [a-z0-9_]";
  for (auto g : detail::guards_of(^^M))
    if (!detail::good_guard<M>(g)) return pre + "a guard must be bool(const context&) or task<bool>(context&)";

  std::string err;
  std::size_t ctors = 0;
  template for (constexpr info m : std::define_static_array(members_of(^^M, access_context::unchecked()))) {
    if (!err.empty()) continue;
    if constexpr (is_variable(m)) {
      if (is_static_member(m) && !is_const_type(type_of(m)))
        err = pre + "static member '" + std::string(identifier_of(m)) +
              "' is mutable state shared by every shard: use cbot::shared<T> or a manager (module state is per shard)";
    } else if constexpr (is_type(m)) {
      if (has_identifier(m) && identifier_of(m) == "config" && !is_aggregate_type(m))
        err = pre + "config must be an aggregate (it is read from config.json)";
    } else if constexpr (is_function(m)) {
      if (is_constructor(m) && !is_copy_constructor(m) && !is_move_constructor(m) && is_user_declared(m)) ++ctors;
      constexpr auto ons = std::define_static_array(detail::on_of(m));
      if constexpr (!annotations_of_with_type(m, ^^cbot::on_dialog_interrupted_t).empty()) {
        constexpr auto ps = std::define_static_array(parameters_of(m));
        if (!is_public(m) || is_static_member(m) || ps.size() != 2 || type_of(ps[0]) != ^^cbot::context& ||
            detail::plain(remove_reference(type_of(ps[1]))) != ^^cbot::interrupted_dialog || return_type_of(m) != ^^cbot::task<void>)
          err = pre + "'" + std::string(identifier_of(m)) +
                "': on_dialog_interrupted takes (context&, interrupted_dialog) and returns task<>; a public, non-static method";
      } else if constexpr (ons.size() == 0) {
        if (has_identifier(m) && (identifier_of(m) == "start" || identifier_of(m) == "stop") &&
            (!parameters_of(m).empty() || return_type_of(m) != ^^cbot::task<void>))
          err = pre + std::string(identifier_of(m)) + "() takes no parameters and returns task<>";
      } else {
        std::string h = pre + "handler '" + std::string(identifier_of(m)) + "': ";
        constexpr kind k = detail::kind_of(ons[0]);
        constexpr auto params = std::define_static_array(parameters_of(m));
        auto r = return_type_of(m);
        bool returns_ok = r == ^^cbot::task<void> || r == ^^void || r == ^^cbot::task<std::string> || detail::text_result(r);
        if (k == kind::middleware || k == kind::error) returns_ok = r == ^^cbot::task<void>;
        auto got = detail::signature(m);
        if (ons.size() > 1) {
          err = h + "more than one cbot::on:: annotation";
        } else if (k == kind::job) {
          if (!is_public(m) || is_static_member(m) || params.size() != 2 || type_of(params[0]) != ^^cbot::job_context& ||
              r != ^^cbot::task<void> || !std::meta::is_class_type(detail::plain(remove_reference(type_of(params[1])))))
            err = h + "on::job takes (job_context&, T) with T a job struct and returns task<>; a public, non-static method, got " + got;
        } else if (!is_public(m)) {
          err = h + "a handler must be public";
        } else if (is_static_member(m)) {
          err = h + "a handler must not be static";
        } else if (params.empty() || type_of(params[0]) != ^^cbot::context&) {
          err = h + "the first parameter must be context&, got " + got;
        } else if (!returns_ok) {
          err = h + "returns " + detail::type_name(r) +
                (k == kind::middleware || k == kind::error ? "; expected task<>" : "; expected task<>, void, a string or task<std::string>");
        } else if (k == kind::button) {
          if constexpr (params.size() != 2) {
            err = h + "on::button handler takes (context&, T), got " + got;
          } else {
            using T = std::remove_cvref_t<typename[:type_of(params[1]):]>;
            if constexpr (!cbot::button_data<T>)
              err = h + "'" + detail::type_name(type_of(params[1])) + "' is not button data: " +
                    detail::str(cbot::button_schema::error<T>());
          }
        } else if (k == kind::command) {
          bool one_struct = false;
          if constexpr (params.size() == 2) {
            using A = std::remove_cvref_t<typename[:type_of(params[1]):]>;
            one_struct = cbot::detail::command_struct<A>;
          }
          for (std::size_t i = 1; i < params.size() && !one_struct; ++i)
            if (err.empty() && !detail::command_param(type_of(params[i])))
              err = h + "command arguments must be integers, double, std::string or std::optional of those, or one struct of them, got " + got;
        } else if (k == kind::middleware) {
          if (params.size() != 2 || type_of(params[1]) != ^^cbot::next) err = h + "on::middleware takes (context&, next), got " + got;
        } else if (k == kind::error) {
          if (params.size() != 2 || detail::plain(remove_reference(type_of(params[1]))) != dealias(^^decltype(std::current_exception())))
            err = h + "on::error takes (context&, std::exception_ptr), got " + got;
        } else if (params.size() != 1) {
          err = h + std::string(detail::kind_name(k)) + " handler takes (context&), got " + got;
        }
        if (err.empty()) {
          auto own = detail::own_interrupted_of(m);
          if (own.size() > 1)
            err = h + "more than one on_interrupted<&f>";
          else if (own.size() == 1 && !detail::good_own_interrupted<M>(own[0]))
            err = h + "on_interrupted<&f>: f takes (context&, interrupted_dialog) and returns task<>, a method of the module";
        }
        if (err.empty())
          for (auto g : detail::guards_of(m))
            if (!detail::good_guard<M>(g))
              err = h + "a guard must be bool(const context&) or task<bool>(context&), free or a method of the module";
      }
    }
  }
  if (err.empty() && ctors > 1) err = pre + "more than one constructor: dependencies come through one constructor";
  return err;
}

template <class M>
consteval std::string_view rules_error() {
  return std::define_static_string(rules_error_of<M>());
}

template <class M>
concept valid_module = rules_error<M>().empty();

// ---- services (spec G.1, plan 4e task 2) ----

// The name of a service class ("" if it is not marked [[=cbot::service("name")]]).
consteval std::string_view service_name_of(std::meta::info cls) {
  cls = std::meta::dealias(cls);  // an alias (remote<S>::service_type) has no annotations of its own
  auto a = std::meta::annotations_of_with_type(cls, ^^cbot::service_t);
  return a.empty() ? std::string_view() : std::string_view(std::meta::extract<cbot::service_t>(a[0]).name);
}
consteval bool is_single_service(std::meta::info cls) {
  return !std::meta::annotations_of_with_type(std::meta::dealias(cls), ^^cbot::single_t).empty();
}

template <class S>
consteval std::string service_error_of() {
  using namespace std::meta;
  using detail::info;
  std::string name = detail::str(service_name_of(^^S));
  if (name.empty())
    return "class '" + std::string(display_string_of(^^S)) + "' is not a service: mark it [[=cbot::service(\"name\")]]";
  std::string pre = "service '" + name + "': ";
  if (name.size() > 32 || !std::ranges::all_of(name, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }))
    return pre + "the name must be 1..32 characters of [a-z0-9_]";
  if (!module_name_of(^^S).empty()) return pre + "a class is either a module or a service, not both";
  std::string err;
  std::size_t ctors = 0;
  template for (constexpr info m : std::define_static_array(members_of(^^S, access_context::unchecked()))) {
    if (!err.empty()) continue;
    if constexpr (is_variable(m)) {
      if (is_static_member(m) && !is_const_type(type_of(m)))
        err = pre + "static member '" + std::string(identifier_of(m)) +
              "' is mutable state shared by every shard: use cbot::shared<T>, a manager or [[=cbot::single]]";
    } else if constexpr (is_type(m)) {
      if (has_identifier(m) && identifier_of(m) == "config" && !is_aggregate_type(m))
        err = pre + "config must be an aggregate (it is read from config.json)";
    } else if constexpr (is_function(m)) {
      if constexpr (!detail::on_of(m).empty()) {
        err = pre + "'" + std::string(identifier_of(m)) + "': a service has no handlers (cbot::on::...): make it a module";
      } else if constexpr (is_constructor(m) && !is_copy_constructor(m) && !is_move_constructor(m) && is_user_declared(m)) {
        ++ctors;
        template for (constexpr info p : std::define_static_array(parameters_of(m))) {
          constexpr info t = detail::plain(remove_reference(type_of(p)));
          if (err.empty() && !module_name_of(t).empty())
            err = pre + "it cannot take module '" + detail::str(module_name_of(t)) +
                  "': services are made before the modules (a module may take the service instead)";
        }
      } else if constexpr (has_identifier(m) && identifier_of(m) == "run") {
        if (!parameters_of(m).empty())
          err = pre + "run() takes no parameters (no std::stop_token): stopping the bot cancels run() as it does a handler";
        else if (return_type_of(m) != ^^cbot::task<void>)
          err = pre + "run() returns task<>";
      } else if constexpr (has_identifier(m) && (identifier_of(m) == "start" || identifier_of(m) == "stop")) {
        if (!parameters_of(m).empty() || return_type_of(m) != ^^cbot::task<void>)
          err = pre + std::string(identifier_of(m)) + "() takes no parameters and returns task<>";
      }
    }
  }
  if (err.empty() && ctors > 1) err = pre + "more than one constructor: dependencies come through one constructor";
  return err;
}

// Why S is not a correct service ("" if it is).
template <class S>
consteval std::string_view service_error() {
  return std::define_static_string(service_error_of<S>());
}

}  // namespace cbot::modules
