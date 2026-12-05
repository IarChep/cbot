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
import cbot.storage.collection;
import cbot.manager.entity;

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

// ---- collection implementations found by the scan: [[=cbot::collection_impl("name")]] ----

namespace cbot::modules::detail {

consteval std::string_view impl_name_of(std::meta::info cls) {
  auto a = std::meta::annotations_of_with_type(cls, ^^cbot::collection_impl_t);
  return a.empty() ? std::string_view() : std::string_view(std::meta::extract<cbot::collection_impl_t>(a[0]).name);
}
consteval void collect_impls(std::meta::info ns, std::vector<std::meta::info>& out) {
  for (auto m : std::meta::members_of(ns, std::meta::access_context::unchecked())) {
    if (std::meta::is_namespace(m) && !std::meta::is_namespace_alias(m))
      collect_impls(m, out);
    else if (std::meta::is_type(m) && std::meta::is_class_type(m) && !impl_name_of(m).empty())
      out.push_back(m);
  }
}
template <auto... Roots>
consteval std::vector<std::meta::info> impls_of() {
  std::vector<std::meta::info> out;
  auto take = [&](auto root) {
    if constexpr (std::same_as<decltype(root), std::meta::info>) {
      if (root != ^^:: && std::meta::is_namespace(root)) collect_impls(root, out);
    }
  };
  (take(Roots), ...);
  return out;
}

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// Registers every collection implementation the scan finds (cbot::app does this at construction).
template <auto... Roots>
void register_collection_impls() {
  template for (constexpr auto c : std::define_static_array(detail::impls_of<Roots...>())) {
    static_assert(cbot::storage::collection_impl_type<typename[:c:]>,
                  "[[=cbot::collection_impl]]: needs key_type, value_type, a constructor from storage::role_handle& and "
                  "get/put/create/replace/remove");
    cbot::storage::register_collection_impl<typename[:c:]>(std::string(detail::impl_name_of(c)));
  }
}

}  // namespace cbot::modules

// ---- entities found by the scan: [[=cbot::entity("name")]] (spec C.8: modules, services, entities) ----

namespace cbot::modules::detail {

consteval void collect_entities(std::meta::info ns, std::vector<std::meta::info>& out) {
  for (auto m : std::meta::members_of(ns, std::meta::access_context::unchecked())) {
    if (std::meta::is_namespace(m) && !std::meta::is_namespace_alias(m))
      collect_entities(m, out);
    else if (std::meta::is_type(m) && std::meta::is_class_type(m) && !std::meta::annotations_of_with_type(m, ^^cbot::entity_t).empty())
      out.push_back(m);
  }
}
template <auto... Roots>
consteval std::vector<std::meta::info> entities_of() {
  std::vector<std::meta::info> out;
  auto take = [&](auto root) {
    if constexpr (std::same_as<decltype(root), std::meta::info>) {
      if (root != ^^:: && std::meta::is_namespace(root)) collect_entities(root, out);
    }
  };
  (take(Roots), ...);
  return out;
}

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// The entity types under the roots (their managers are opened at start: a schema error stops it).
template <auto... Roots>
consteval std::span<const std::meta::info> scan_entities() {
  return std::define_static_array(detail::entities_of<Roots...>());
}

}  // namespace cbot::modules

export namespace cbot::modules::detail {

// The constructor that takes the dependencies (^^void: default-constructed). Modules and services.
consteval std::meta::info ctor_of(std::meta::info m) {
  for (auto f : std::meta::members_of(m, std::meta::access_context::unchecked()))
    if (std::meta::is_constructor(f) && std::meta::is_user_declared(f) && !std::meta::is_copy_constructor(f) &&
        !std::meta::is_move_constructor(f))
      return f;
  return ^^void;
}
consteval std::vector<std::meta::info> params_of(std::meta::info m) {
  auto c = ctor_of(m);
  if (c == ^^void) return {};
  return std::meta::parameters_of(c);
}

}  // namespace cbot::modules::detail

// ---- services found by the scan (spec G.1, C.5, C.8; plan 4e task 2): [[=cbot::service("name")]]
// under the roots, and any service a module's or a service's constructor takes (pulled in from
// anywhere). Ordered by name, then dependencies first. ----

namespace cbot::modules::detail {

consteval void collect_services(std::meta::info ns, std::vector<std::meta::info>& out) {
  for (auto m : std::meta::members_of(ns, std::meta::access_context::unchecked())) {
    if (std::meta::is_namespace(m) && !std::meta::is_namespace_alias(m))
      collect_services(m, out);
    else if (std::meta::is_type(m) && std::meta::is_class_type(m) && !service_name_of(m).empty())
      out.push_back(m);
  }
}

// The service a constructor parameter names (S& or cbot::remote<S>&), or ^^void. cbot::remote lives
// in cbot.modules.inject (it needs the shard set): known here by its name.
consteval std::meta::info service_param(std::meta::info param_type) {
  auto t = plain(std::meta::remove_reference(param_type));
  if (std::meta::has_template_arguments(t)) {
    auto tm = std::meta::template_of(t);
    if (std::meta::identifier_of(tm) == "remote" && std::meta::parent_of(tm) == ^^cbot)
      t = plain(std::meta::template_arguments_of(t)[0]);
  }
  return service_name_of(t).empty() ? ^^void : t;
}

struct found_services {
  std::vector<std::meta::info> services;  // dependencies first
  std::string error;
};

template <auto... Roots>
consteval found_services services_all() {
  found_services f;
  std::vector<std::meta::info> svc;
  auto take = [&](auto root) {
    if constexpr (std::same_as<decltype(root), std::meta::info>) {
      if (root != ^^:: && std::meta::is_namespace(root))
        collect_services(root, svc);
      else if (std::meta::is_type(root) && std::meta::is_class_type(root) && !service_name_of(root).empty())
        svc.push_back(root);
    }
  };
  (take(Roots), ...);
  std::vector<std::meta::info> work = scan_all<Roots...>().modules;
  work.insert(work.end(), svc.begin(), svc.end());
  for (std::size_t i = 0; i < work.size(); ++i)  // grows: a pulled-in service's own dependencies too
    for (auto p : params_of(work[i])) {
      auto s = service_param(std::meta::type_of(p));
      if ((s != ^^void) && std::ranges::find(work, s) == work.end()) {
        work.push_back(s);
        svc.push_back(s);
      }
    }
  std::vector<std::meta::info> unique;
  for (auto s : svc)
    if (std::ranges::find(unique, s) == unique.end()) unique.push_back(s);
  std::ranges::sort(unique, [](std::meta::info a, std::meta::info b) { return service_name_of(a) < service_name_of(b); });
  auto modules = scan_all<Roots...>().modules;
  for (std::size_t i = 0; i < unique.size(); ++i) {
    auto n = service_name_of(unique[i]);
    if (i > 0 && n == service_name_of(unique[i - 1])) {
      f.error = "cbot::app: two services named '" + str(n) + "': " + qualified(unique[i - 1]) + " and " + qualified(unique[i]);
      return f;
    }
    for (auto m : modules)
      if (module_name_of(m) == n) {
        f.error = "cbot::app: a module and a service are both named '" + str(n) + "': " + qualified(m) + " and " + qualified(unique[i]);
        return f;
      }
  }
  // dependencies first; a cycle is reported with its path
  std::vector<int> state(unique.size(), 0);
  std::vector<std::size_t> path;
  auto visit = [&](this auto& self, std::size_t i) -> void {
    if (!f.error.empty() || state[i] == 2) return;
    if (state[i] == 1) {
      f.error = "services depend on each other in a cycle:";
      for (auto p : path) f.error += " " + str(service_name_of(unique[p])) + " ->";
      f.error += " " + str(service_name_of(unique[i]));
      return;
    }
    state[i] = 1;
    path.push_back(i);
    for (auto p : params_of(unique[i])) {
      auto s = service_param(std::meta::type_of(p));
      for (std::size_t j = 0; j < unique.size(); ++j)
        if (unique[j] == s) self(j);
    }
    path.pop_back();
    state[i] = 2;
    f.services.push_back(unique[i]);
  };
  for (std::size_t i = 0; i < unique.size(); ++i) visit(i);
  return f;
}

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// The app's services, dependencies first.
template <auto... Roots>
consteval std::span<const std::meta::info> scan_services() {
  return std::define_static_array(detail::services_all<Roots...>().services);
}

// The first problem of the app's services: names, a cycle, then the rules of each ("" = none).
template <auto... Roots>
consteval std::string_view services_error() {
  constexpr auto e = std::define_static_string(detail::services_all<Roots...>().error);
  if (!std::string_view(e).empty()) return e;
  template for (constexpr auto s : scan_services<Roots...>()) {
    constexpr auto r = service_error<typename[:s:]>();
    if (!r.empty()) return r;
  }
  return "";
}

}  // namespace cbot::modules

export namespace cbot::modules {

// The start line of an app (spec C.8): what the scan found, so that a forgotten import shows.
//   found 3 module(s): admin, catalog, shop; 2 service(s): mailer, visits (single); 1 entit(ies)
template <auto... Roots>
consteval std::string_view found_report() {
  std::string out = "found " + detail::num(scan<Roots...>().size()) + " module(s):";
  bool first = true;
  for (auto m : scan<Roots...>()) {
    out += (first ? " " : ", ") + detail::str(module_name_of(m));
    first = false;
  }
  out += "; " + detail::num(scan_services<Roots...>().size()) + " service(s):";
  first = true;
  for (auto sv : scan_services<Roots...>()) {
    out += (first ? " " : ", ") + detail::str(service_name_of(sv)) + (is_single_service(sv) ? " (single)" : "");
    first = false;
  }
  out += "; " + detail::num(scan_entities<Roots...>().size()) + " entit(ies)";
  return std::define_static_string(out);
}

}  // namespace cbot::modules
