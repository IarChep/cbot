// Finding the modules of an app (spec C.8): cbot::app<^^shop> scans namespace shop and the
// namespaces in it for classes marked [[=cbot::module]]; a class root is taken as it is. Only what
// is imported where the app is declared is visible: the usual layout is one project module that
// `export import`s every bot module. members_of gives no order, so modules are sorted by
// [[=cbot::priority]] (higher first), then by name: the order of catch-all rules never depends on
// imports or file layout.
export module cbot.modules.scan;
import std;
export import cbot.modules.rules;
import cbot.storage;
import cbot.storage.roles;

export namespace cbot {

// cbot::app<^^shop, cbot::expect_modules(12)>: a compile error listing what was found unless the
// scan finds exactly n modules (a forgotten import cannot be noticed otherwise).
struct expect_modules_t {
  std::size_t n;
};
consteval expect_modules_t expect_modules(std::size_t n) { return {n}; }

}  // namespace cbot

namespace cbot::modules::detail {

consteval std::string num(std::size_t v) {  // std::to_string is not constexpr in libstdc++ 16
  std::string s;
  do s.insert(s.begin(), char('0' + v % 10)); while (v /= 10);
  return s;
}

consteval bool is_disabled(std::meta::info cls) {
  return !std::meta::annotations_of_with_type(cls, ^^cbot::disabled_t).empty();
}

consteval int priority_of(std::meta::info cls) {
  auto a = std::meta::annotations_of_with_type(cls, ^^cbot::priority);
  return a.empty() ? 0 : std::meta::extract<cbot::priority>(a[0]).value;
}

consteval std::string qualified(std::meta::info cls) {
  std::string out(std::meta::identifier_of(cls));
  for (auto p = std::meta::parent_of(cls); p != ^^::; p = std::meta::parent_of(p))
    if (std::meta::has_identifier(p)) out = std::string(std::meta::identifier_of(p)) + "::" + out;
  return out;
}

consteval void collect(std::meta::info ns, std::vector<std::meta::info>& out) {
  for (auto m : std::meta::members_of(ns, std::meta::access_context::unchecked())) {
    if (std::meta::is_namespace(m) && !std::meta::is_namespace_alias(m))
      collect(m, out);
    else if (std::meta::is_type(m) && std::meta::is_class_type(m) && !modules::module_name_of(m).empty() && !is_disabled(m))
      out.push_back(m);
  }
}

struct found {
  std::vector<std::meta::info> modules;
  std::string error;
};

template <auto... Roots>
consteval found scan_all() {
  found f;
  std::optional<std::size_t> expected;
  auto take = [&](auto root) {
    if (!f.error.empty()) return;
    if constexpr (std::same_as<decltype(root), cbot::expect_modules_t>) {
      expected = root.n;
    } else if constexpr (std::same_as<decltype(root), std::meta::info>) {
      if (root == ^^::) {
        f.error = "cbot::app: the global namespace cannot be scanned (it holds std and everything else): name your namespace";
      } else if (std::meta::is_namespace(root)) {
        collect(root, f.modules);
      } else if (std::meta::is_type(root) && std::meta::is_class_type(root) && !module_name_of(root).empty()) {
        if (!is_disabled(root)) f.modules.push_back(root);
      } else {
        f.error = "cbot::app: '" + std::string(std::meta::display_string_of(root)) +
                  "' is not a module: a root is a namespace or a class marked [[=cbot::module(\"name\")]]";
      }
    } else {
      f.error = "cbot::app: a root is a namespace, a module class (^^name) or cbot::expect_modules(n)";
    }
  };
  (take(Roots), ...);
  if (!f.error.empty()) return f;
  // one class reached through two roots counts once
  std::vector<std::meta::info> unique;
  for (auto m : f.modules)
    if (std::ranges::find(unique, m) == unique.end()) unique.push_back(m);
  f.modules = unique;
  std::ranges::sort(f.modules, [](std::meta::info a, std::meta::info b) {
    if (priority_of(a) != priority_of(b)) return priority_of(a) > priority_of(b);
    return module_name_of(a) < module_name_of(b);
  });
  for (std::size_t i = 1; i < f.modules.size(); ++i)
    if (module_name_of(f.modules[i]) == module_name_of(f.modules[i - 1])) {
      f.error = "cbot::app: two modules named '" + detail::str(module_name_of(f.modules[i])) +
                "': " + qualified(f.modules[i - 1]) + " and " + qualified(f.modules[i]);
      return f;
    }
  if (expected && *expected != f.modules.size()) {
    f.error = "cbot::app: expected " + num(*expected) + " modules, found " + num(f.modules.size()) + ":";
    for (std::size_t i = 0; i < f.modules.size(); ++i) f.error += (i ? ", " : " ") + detail::str(module_name_of(f.modules[i]));
  }
  return f;
}

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// Why the roots do not make an app ("" if they do).
template <auto... Roots>
consteval std::string_view scan_error() {
  return std::define_static_string(detail::scan_all<Roots...>().error);
}

// The first problem of the app: its roots, then the rules of each module ("" = none).
template <auto... Roots>
consteval std::string_view app_error() {
  auto e = scan_error<Roots...>();
  if (!e.empty()) return e;
  template for (constexpr auto m : std::define_static_array(detail::scan_all<Roots...>().modules)) {
    constexpr auto r = rules_error<typename[:m:]>();
    if (!r.empty()) return r;
  }
  return "";
}

// The app's modules in rule order.
template <auto... Roots>
consteval std::span<const std::meta::info> scan() {
  return std::define_static_array(detail::scan_all<Roots...>().modules);
}

}  // namespace cbot::modules

// ---- storage providers found by the scan (spec 2): classes marked [[=cbot::storage_provider("x")]] ----

namespace cbot::modules::detail {

consteval std::string_view provider_scheme_of(std::meta::info cls) {
  auto a = std::meta::annotations_of_with_type(cls, ^^cbot::storage_provider_t);
  return a.empty() ? std::string_view() : std::string_view(std::meta::extract<cbot::storage_provider_t>(a[0]).scheme);
}

consteval void collect_providers(std::meta::info ns, std::vector<std::meta::info>& out) {
  for (auto m : std::meta::members_of(ns, std::meta::access_context::unchecked())) {
    if (std::meta::is_namespace(m) && !std::meta::is_namespace_alias(m))
      collect_providers(m, out);
    else if (std::meta::is_type(m) && std::meta::is_class_type(m) && !provider_scheme_of(m).empty())
      out.push_back(m);
  }
}

template <auto... Roots>
consteval std::vector<std::meta::info> providers_of() {
  std::vector<std::meta::info> out;
  auto take = [&](auto root) {
    if constexpr (std::same_as<decltype(root), std::meta::info>) {
      if (root != ^^:: && std::meta::is_namespace(root)) collect_providers(root, out);
    }
  };
  (take(Roots), ...);
  return out;
}

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// The storage provider types under the roots.
template <auto... Roots>
consteval std::span<const std::meta::info> scan_providers() {
  return std::define_static_array(detail::providers_of<Roots...>());
}

// Registers every provider the scan finds for its scheme (cbot::app does this at construction).
template <auto... Roots>
void register_providers() {
  template for (constexpr auto p : scan_providers<Roots...>()) {
    static_assert(cbot::storage::storage_provider_type<typename[:p:]>,
                  "[[=cbot::storage_provider]]: the type is not a provider (static task<P> open(const url&) and a sql or records facet)");
    cbot::storage::register_provider<typename[:p:]>(std::string(detail::provider_scheme_of(p)));
  }
}

}  // namespace cbot::modules
