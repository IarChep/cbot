// The modules of one shard (spec C.5, C.8, B.7): made in that shard's thread, in dependency order,
// from their constructors' parameters, which are read by reflection:
//   another module of the app   -> that module on the same shard
//   tg::api&, bot_base&, storage::database& -> the shard's (database: the default role)
//   storage::role<"cache">&, storage::role<"cache", P>& -> that role of the shard (P: bound in code)
//   cbot::manager<E>&           -> this shard's manager of entity E (spec F)
//   const M::config&            -> config.json "modules": {"<name>": {...}} (defaults when absent)
//   anything else, T&           -> what b.provide<T>(factory) made on this shard
// A cycle between modules is a compile error. "enabled": false in a module's section leaves it out;
// a module that an enabled one needs cannot be left out (an error at start). start() runs after
// storage is open and before updates come, stop() in reverse order when the bot stops.
export module cbot.modules.inject;
import std;
import cbot.error;
import cbot.json;
import cbot.log;
import cbot.config.check;
import cbot.core;
import cbot.tg.api;
import cbot.storage.database;
import cbot.bot.context;
export import cbot.modules.scan;

export namespace cbot::modules {

// Objects the modules' constructors ask for that the library does not know: one per shard, made
// by the factory in the shard's thread.
class providers {
 public:
  template <class T, class F>
    requires std::convertible_to<std::invoke_result_t<F&>, T>
  void add(F factory) {
    make_[std::type_index(typeid(T))] = [f = std::move(factory)]() mutable -> std::shared_ptr<void> {
      return std::make_shared<T>(f());
    };
  }
  std::shared_ptr<void> make(std::type_index t) const {
    auto it = make_.find(t);
    return it == make_.end() ? nullptr : it->second();
  }

 private:
  std::map<std::type_index, std::function<std::shared_ptr<void>()>> make_;
};

// What a shard gives its modules.
struct shard_env {
  std::size_t shard = 0;
  tg::api* api = nullptr;
  storage::database* db = nullptr;
  storage::shard_storage* storage = nullptr;  // every role (storage::role<"name">&)
  manager_set* managers = nullptr;            // cbot::manager<E>&
  bot_base* bot = nullptr;
  std::string modules_json = {};  // config "modules": {...}, raw
  const providers* provided = nullptr;
};

}  // namespace cbot::modules

namespace cbot::modules::detail {

using std::meta::info;

// The constructor that takes the dependencies (^^void: the module is default-constructed).
consteval info ctor_of(info m) {
  for (auto f : std::meta::members_of(m, std::meta::access_context::unchecked()))
    if (std::meta::is_constructor(f) && std::meta::is_user_declared(f) && !std::meta::is_copy_constructor(f) &&
        !std::meta::is_move_constructor(f))
      return f;
  return ^^void;
}

consteval std::vector<info> params_of(info m) {
  auto c = ctor_of(m);
  if (c == ^^void) return {};
  return std::meta::parameters_of(c);
}

consteval std::optional<std::size_t> index_in(std::span<const info> ms, info t) {
  t = plain(std::meta::remove_reference(t));
  for (std::size_t i = 0; i < ms.size(); ++i)
    if (ms[i] == t) return i;
  return std::nullopt;
}

struct order_t {
  std::vector<std::size_t> order;  // indexes into the module list, dependencies first
  std::string error;
};

// Depth-first topological order; a cycle is reported with its path.
consteval order_t dependency_order(std::span<const info> ms) {
  order_t r;
  std::vector<int> state(ms.size(), 0);  // 0 new, 1 on the path, 2 done
  std::vector<std::size_t> path;
  auto visit = [&](this auto& self, std::size_t i) -> void {
    if (!r.error.empty() || state[i] == 2) return;
    if (state[i] == 1) {
      r.error = "modules depend on each other in a cycle:";
      for (auto p : path) r.error += " " + str(module_name_of(ms[p])) + " ->";
      r.error += " " + str(module_name_of(ms[i]));
      return;
    }
    state[i] = 1;
    path.push_back(i);
    for (auto p : params_of(ms[i]))
      if (auto d = index_in(ms, std::meta::type_of(p))) self(*d);
    path.pop_back();
    state[i] = 2;
    r.order.push_back(i);
  };
  for (std::size_t i = 0; i < ms.size(); ++i) visit(i);
  return r;
}


}  // namespace cbot::modules::detail

export namespace cbot::modules::detail {

using step = std::move_only_function<task<void>()>;

// Runs the steps one after another. Its body lives in inject.cpp: GCC 16 cannot read a module
// interface that holds coroutine bodies used by templates of other modules ("Bad file data").
task<void> run_steps(std::vector<step> steps);

}  // namespace cbot::modules::detail

export namespace cbot::modules {

// One step per entity under the roots: open its manager on this shard (its collection and schema),
// so a schema error stops the start instead of the first update. Steps, not a coroutine here: see
// run_steps.
template <auto... Roots>
std::vector<detail::step> entity_openers(manager_set& managers) {
  std::vector<detail::step> out;
  template for (constexpr auto e : scan_entities<Roots...>()) {
    out.emplace_back([&managers] { return managers.template get<typename[:e:]>().open(); });
  }
  return out;
}

// Why the modules cannot be made in some order ("" if they can): a dependency cycle.
template <auto... Roots>
consteval std::string_view cycle_error() {
  return std::define_static_string(detail::dependency_order(scan<Roots...>()).error);
}

template <auto... Roots>
class shard_set {
  static constexpr std::span<const std::meta::info> list = scan<Roots...>();
  static constexpr std::size_t count = list.size();
  static constexpr std::string_view cycle = std::define_static_string(detail::dependency_order(list).error);
  static_assert(cycle.empty(), cycle);
  static constexpr auto order = std::define_static_array(detail::dependency_order(list).order);

  template <class M>
  static constexpr std::size_t index_of = *detail::index_in(list, ^^M);

  // (not `using modules_t = [:...:]`: a splice alias in a class template breaks the module file for
  // interfaces that import this one, GCC 16 "Bad file data")
  template <std::size_t... I>
  static auto optionals(std::index_sequence<I...>) -> std::tuple<std::optional<typename[:list[I]:]>...>;
  using modules_t = decltype(optionals(std::make_index_sequence<count>()));

 public:
  // Makes the enabled modules (constructors run here, on the shard's thread).
  explicit shard_set(shard_env env) : env_(std::move(env)) {
    auto sections = env_.modules_json.empty() ? std::vector<std::pair<std::string, std::string>>{}
                                              : json::fields(env_.modules_json);
    for (auto& [name, text] : sections) sections_[name] = text;
    template for (constexpr auto m : list) {
      using M = typename[:m:];
      enabled_[index_of<M>] = section_enabled(module_name<M>());
    }
    check_enabled_dependencies();
    template for (constexpr auto i : order) make<typename[:list[i]:]>();
  }
  ~shard_set() { destroy(); }
  shard_set(const shard_set&) = delete;
  shard_set& operator=(const shard_set&) = delete;

  // start() of every enabled module, dependencies first.
  task<void> start() {
    std::vector<detail::step> steps;
    template for (constexpr auto i : order) {
      using M = typename[:list[i]:];
      if constexpr (requires(M& x) { x.start(); })
        if (auto* x = get<M>()) steps.emplace_back([x] { return x->start(); });
    }
    return detail::run_steps(std::move(steps));
  }
  // stop() in reverse order. The modules stay until the set is destroyed.
  task<void> stop() {
    std::vector<detail::step> steps;
    template for (constexpr auto i : order) {
      using M = typename[:list[i]:];
      if constexpr (requires(M& x) { x.stop(); })
        if (auto* x = get<M>()) steps.emplace_back([x] { return x->stop(); });
    }
    std::ranges::reverse(steps);
    return detail::run_steps(std::move(steps));
  }

  // This shard's instance of M, nullptr when M is switched off in the config.
  template <class M>
  M* get() noexcept {
    auto& o = std::get<index_of<M>>(mods_);
    return o ? &*o : nullptr;
  }
  bool enabled(std::size_t i) const noexcept { return enabled_[i]; }
  static consteval std::span<const std::meta::info> modules() noexcept { return list; }

 private:
  bool section_enabled(std::string_view name) const {
    auto it = sections_.find(std::string(name));
    if (it == sections_.end()) return true;
    for (auto& [k, v] : json::fields(it->second))
      if (k == "enabled") return v != "false";
    return true;
  }

  void check_enabled_dependencies() const {
    template for (constexpr auto m : list) {
      using M = typename[:m:];
      if (enabled_[index_of<M>])
        template for (constexpr auto p : std::define_static_array(detail::params_of(m))) {
          constexpr auto d = detail::index_in(list, std::meta::type_of(p));
          if constexpr (d.has_value())
            if (!enabled_[*d])
              throw config_error(std::format("config: module '{}' needs module '{}', which is switched off (\"enabled\": false)",
                                             module_name<M>(), module_name_of(list[*d])));
        }
    }
  }

  template <class P>
  P resolve(std::string_view owner) {
    using T = std::remove_cvref_t<P>;
    constexpr auto d = detail::index_in(list, ^^T);
    if constexpr (d.has_value()) {
      return *std::get<*d>(mods_);
    } else if constexpr (std::same_as<T, tg::api>) {
      return *env_.api;
    } else if constexpr (std::same_as<T, storage::database>) {
      if (!env_.db) throw config_error(std::format("module '{}' needs storage, and the bot has none", owner));
      return *env_.db;
    } else if constexpr (storage::is_role<T>) {
      if (!env_.storage) throw config_error(std::format("module '{}' needs storage role \"{}\", and the bot has no storage", owner, T::name));
      auto& made = provided_[std::type_index(typeid(T))];  // one per shard, shared by the modules that ask
      if (!made) {
        try {
          made = std::make_shared<T>(*env_.storage);
        } catch (const std::exception& e) {
          throw config_error(std::format("module '{}': {}", owner, e.what()));
        }
      }
      return *static_cast<T*>(made.get());
    } else if constexpr (is_manager<T>) {
      if (!env_.managers) throw config_error(std::format("module '{}' needs a manager, and the bot has no storage", owner));
      return env_.managers->template get<typename T::value_type>();
    } else if constexpr (std::same_as<T, bot_base>) {
      if (!env_.bot) throw config_error(std::format("module '{}' needs the bot, and there is none here", owner));
      return *env_.bot;
    } else {
      auto& made = provided_[std::type_index(typeid(T))];  // one per shard, shared by the modules that ask
      if (!made && env_.provided) made = env_.provided->make(std::type_index(typeid(T)));
      if (!made)
        throw config_error(std::format("module '{}' needs {}: give it with b.provide<{}>(factory)", owner,
                                       std::meta::display_string_of(^^T), std::meta::display_string_of(^^T)));
      return *static_cast<T*>(made.get());
    }
  }

  template <class M>
  void make() {
    if (!enabled_[index_of<M>]) return;
    constexpr auto c = detail::ctor_of(^^M);
    if constexpr (c == ^^void)
      std::get<index_of<M>>(mods_).emplace();
    else
      make_with<M>(std::make_index_sequence<std::meta::parameters_of(c).size()>());
  }

  // (no captured span of reflections: a lambda holding one would have to be consteval)
  template <class M, std::size_t... I>
  void make_with(std::index_sequence<I...>) {
    std::get<index_of<M>>(mods_).emplace(
        arg<M, typename[:std::meta::type_of(std::meta::parameters_of(detail::ctor_of(^^M))[I]):]>()...);
  }

  template <class M, class P>
  P arg() {
    using T = std::remove_cvref_t<P>;
    if constexpr (requires { typename M::config; }) {
      if constexpr (std::same_as<T, typename M::config>) return config<M>();
      else return resolve<P>(module_name<M>());
    } else {
      return resolve<P>(module_name<M>());
    }
  }

  template <class M>
  const typename M::config& config() {
    auto& slot = configs_[std::string(module_name<M>())];
    if (!slot) {
      // checked as the bot's config is: every error with its path, CBOT__MODULES__<NAME>__<FIELD>
      // overrides, [[=cbot::range]] / required / secret; "enabled" is the app's key, not the module's
      auto path = std::format("modules.{}", module_name<M>());
      auto it = sections_.find(std::string(module_name<M>()));
      auto r = check_config<typename M::config>(it == sections_.end() ? std::string_view() : std::string_view(it->second),
                                                process_env(), path);
      std::erase(r.unknown, path + ".enabled");
      if (!r.errors.empty()) {
        std::string what = std::format("config: {} problem(s):", r.errors.size());
        for (auto& e : r.errors) what += "\n  " + e;
        throw config_error(what);
      }
      if (!r.unknown.empty() && env_.shard == 0) {
        std::string keys;
        for (auto& k : r.unknown) keys += (keys.empty() ? "" : ", ") + k;
        log::warn("config: unknown key(s) {} (a typo?)", keys);
      }
      slot = std::make_shared<typename M::config>(std::move(r.value));
    }
    return *static_cast<const typename M::config*>(slot.get());
  }

  void destroy() noexcept {
    template for (constexpr auto k : std::define_static_array(std::views::iota(std::size_t(0), order.size()))) {
      std::get<order[order.size() - 1 - k]>(mods_).reset();
    }
  }

  shard_env env_;
  std::map<std::string, std::string, std::less<>> sections_;
  std::map<std::string, std::shared_ptr<void>> configs_;  // each module's config, alive as long as it
  std::map<std::type_index, std::shared_ptr<void>> provided_;  // what provide<T> made for this shard
  std::vector<bool> enabled_ = std::vector<bool>(count);  // (std::array<bool, count> here: GCC 16 "Bad file data")
  modules_t mods_;
};

}  // namespace cbot::modules
