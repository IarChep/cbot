// The modules of one shard (spec C.5, C.8, B.7): made in that shard's thread, in dependency order,
// from their constructors' parameters, which are read by reflection:
//   another module of the app   -> that module on the same shard
//   tg::api&, storage::database& -> the shard's (database: the default role)
//   storage::role<"cache">&, storage::role<"cache", P>& -> that role of the shard (P: bound in code)
//   cbot::manager<E>&           -> this shard's manager of entity E (spec F)
//   cbot::jobs_t&               -> this shard's job scheduler (phase 5 C.2: services schedule jobs)
//   const M::config&            -> config.json "modules": {"<name>": {...}} (defaults when absent)
//   a service S&                -> this shard's S (spec G.1; services are made first, in their order)
//   anything else, const T&     -> this shard's copy of what bot.provide(obj) got
// Services take the same parameters (but no module) and read "services": {"<name>": {...}}. A
// service's start() runs before the modules', its run() is spawned then and cancelled when the bot
// stops, after the modules' stop(); then its stop().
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
  jobs_t* jobs = nullptr;                     // cbot::jobs_t&
  std::string modules_json = {};   // config "modules": {...}, raw
  std::string services_json = {};  // config "services": {...}, raw
  const providers* provided = nullptr;
};

}  // namespace cbot::modules

namespace cbot::modules::detail {
// This shard's instance of service S while its shard set holds it: cbot::service<S>() reads it with
// no lookup (module linkage, not exported; probe lib/tools/probes/phase4e/tlvar).
template <class S>
inline thread_local S* t_service = nullptr;

// A service of a shard set: clears t_service<S> however it goes (a failed start included).
template <class S>
struct service_slot {
  std::optional<S> v;
  service_slot() = default;
  service_slot(const service_slot&) = delete;
  service_slot& operator=(const service_slot&) = delete;
  ~service_slot() { reset(); }
  void reset() noexcept {
    if (v && t_service<S> == &*v) t_service<S> = nullptr;
    v.reset();
  }
};
}  // namespace cbot::modules::detail

export namespace cbot {

// This shard's instance of service S. cbot::error when S is not made on this shard: the bot is not
// running here, or S is [[=cbot::single]] (then: cbot::remote<S>).
template <class S>
inline S& service() {
  if (auto* p = modules::detail::t_service<S>) return *p;
  throw cbot::error(std::format("service '{}' is not on this shard (a [[=cbot::single]] service: use cbot::remote<{}>)",
                                modules::service_name_of(^^S), std::meta::display_string_of(^^S)));
}

namespace modules::detail {
// A method of S as a value that crosses shards: a member pointer is the same on every thread of the
// program (probe lib/tools/probes/phase4e/method_ref.cpp).
template <class S, class M>
struct [[=cbot::shard_safe{}]] method_ref {
  M m;
};
template <class T>
struct unwrap_task {
  using type = T;
};
template <class T>
struct unwrap_task<task<T>> {
  using type = T;
};
}  // namespace modules::detail

// The way to a [[=cbot::single]] service, which lives on shard 0 only (spec G.1): a module takes
// cbot::remote<S>& (or makes cbot::remote<S>{} anywhere) and calls
//   int n = co_await visits.call(&visits_service::hit, user_id);
// The method runs on shard 0 in its loop, one call after another like any code there; arguments and
// the result are moved across (shard_transferable, checked at compile time as for on_shard). On
// shard 0 the call is direct. cbot::error if S is gone (the bot stopping).
template <class S>
class remote {
 public:
  using service_type = S;

  template <class M, class... A>
    requires std::is_member_function_pointer_v<M> && std::invocable<M, S&, A...>
  task<typename modules::detail::unwrap_task<std::invoke_result_t<M, S&, A...>>::type> call(M m, A... args) {
    using R = typename modules::detail::unwrap_task<std::invoke_result_t<M, S&, A...>>::type;
    modules::detail::method_ref<S, M> ref{m};
    co_return co_await on_shard(
        0, [](modules::detail::method_ref<S, M> r, A... a) { return on_owner<R>(r, std::move(a)...); }, ref, std::move(args)...);
  }

 private:
  template <class R, class M, class... A>
  static task<R> on_owner(modules::detail::method_ref<S, M> r, A... a) {
    auto* s = modules::detail::t_service<S>;
    if (!s) throw cbot::error(std::format("service '{}' is stopped (or not made on shard 0)", modules::service_name_of(^^S)));
    using out = std::invoke_result_t<M, S&, A...>;
    if constexpr (!std::same_as<out, R>)  // task<R>
      co_return co_await (s->*r.m)(std::move(a)...);
    else if constexpr (std::is_void_v<R>)
      (s->*r.m)(std::move(a)...);
    else
      co_return (s->*r.m)(std::move(a)...);
  }
};

namespace modules::detail {
template <class T>
inline constexpr bool is_remote = false;
template <class S>
inline constexpr bool is_remote<remote<S>> = true;
template <class S>
inline remote<S> remote_v{};  // stateless: one for every module that takes remote<S>&
}  // namespace modules::detail

}  // namespace cbot

namespace cbot::modules::detail {

using std::meta::info;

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

namespace detail {
// A module's on::job handler running one job on this shard (the module switched off: logged, the job
// is dropped — it was taken from the store when it fired).
template <class M, std::meta::info F, class T>
task<void> run_module_job(M* m, services* s, T v) {
  if (!m) {
    log::warn("job {}: its module '{}' is switched off on this shard", json::qualified_name<T>(), module_name_of(^^M));
    co_return;
  }
  job_context jc(*s);
  co_await m->[:F:](jc, std::move(v));
}
}  // namespace detail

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

  static constexpr std::span<const std::meta::info> svc_list = scan_services<Roots...>();  // dependencies first
  static constexpr std::size_t svc_count = svc_list.size();
  template <class S>
  static constexpr std::size_t svc_index_of = *detail::index_in(svc_list, ^^S);
  template <std::size_t... I>
  static auto slots(std::index_sequence<I...>) -> std::tuple<detail::service_slot<typename[:svc_list[I]:]>...>;
  using services_t = decltype(slots(std::make_index_sequence<svc_count>()));

  // "module 'x'" or "service 'x'": the owner in error messages
  template <class X>
  static std::string label() {
    if constexpr (!service_name_of(^^X).empty())
      return std::format("service '{}'", service_name_of(^^X));
    else
      return std::format("module '{}'", module_name<X>());
  }

 public:
  // Makes the enabled modules (constructors run here, on the shard's thread).
  explicit shard_set(shard_env env) : env_(std::move(env)) {
    auto sections = env_.modules_json.empty() ? std::vector<std::pair<std::string, std::string>>{}
                                              : json::fields(env_.modules_json);
    for (auto& [name, text] : sections) sections_[name] = text;
    if (!env_.services_json.empty())
      for (auto& [name, text] : json::fields(env_.services_json)) svc_sections_[name] = text;
    template for (constexpr auto m : list) {
      using M = typename[:m:];
      enabled_[index_of<M>] = section_enabled(module_name<M>());
    }
    check_enabled_dependencies();
    template for (constexpr auto s : svc_list) make_service<typename[:s:]>();
    template for (constexpr auto i : order) make<typename[:list[i]:]>();
  }
  ~shard_set() {
    runs_.reset();  // run() frames left (no stop()): cancelled before the services they use go
    destroy();
  }
  shard_set(const shard_set&) = delete;
  shard_set& operator=(const shard_set&) = delete;

  // The services' start() and run() (dependencies first), then start() of every enabled module.
  task<void> start() {
    std::vector<detail::step> steps;
    template for (constexpr auto s : svc_list) {
      using S = typename[:s:];
      if (auto* x = service_of<S>()) {
        if constexpr (requires(S& y) { y.start(); }) steps.emplace_back([x] { return x->start(); });
        if constexpr (requires(S& y) { y.run(); })
          steps.emplace_back([this, x] {
            if (!runs_) runs_.emplace(scope::errors::log);
            runs_->spawn(x->run());
            return detail::run_steps({});
          });
      }
    }
    template for (constexpr auto i : order) {
      using M = typename[:list[i]:];
      if constexpr (requires(M& x) { x.start(); })
        if (auto* x = get<M>()) steps.emplace_back([x] { return x->start(); });
    }
    return detail::run_steps(std::move(steps));
  }
  // The modules' stop() in reverse order, then the services' run() cancelled (and waited for), then
  // their stop() in reverse order. Modules and services stay until the set is destroyed.
  task<void> stop() {
    std::vector<detail::step> steps;
    template for (constexpr auto i : order) {
      using M = typename[:list[i]:];
      if constexpr (requires(M& x) { x.stop(); })
        if (auto* x = get<M>()) steps.emplace_back([x] { return x->stop(); });
    }
    std::ranges::reverse(steps);
    if (runs_)
      steps.emplace_back([this] {
        runs_->request_stop();
        return runs_->join();
      });
    std::vector<detail::step> svc_steps;
    template for (constexpr auto s : svc_list) {
      using S = typename[:s:];
      if constexpr (requires(S& y) { y.stop(); })
        if (auto* x = service_of<S>()) svc_steps.emplace_back([x] { return x->stop(); });
    }
    std::ranges::reverse(svc_steps);
    for (auto& st : svc_steps) steps.push_back(std::move(st));
    return detail::run_steps(std::move(steps));
  }

  // This shard's instance of M, nullptr when M is switched off in the config.
  template <class M>
  M* get() noexcept {
    auto& o = std::get<index_of<M>>(mods_);
    return o ? &*o : nullptr;
  }
  // This shard's instance of service S, nullptr if it is not made here.
  template <class S>
  S* service_of() noexcept {
    auto& slot = std::get<svc_index_of<S>>(svcs_);
    return slot.v ? &*slot.v : nullptr;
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
    constexpr auto sv = detail::index_in(svc_list, ^^T);
    if constexpr (d.has_value()) {
      return *std::get<*d>(mods_);
    } else if constexpr (sv.has_value()) {
      static_assert(!is_single_service(^^T), "a [[=cbot::single]] service lives on shard 0 only: take cbot::remote<S>& instead of S&");
      return *std::get<*sv>(svcs_).v;  // made before whoever asks (services first, dependencies first)
    } else if constexpr (detail::is_remote<T>) {
      static_assert(is_single_service(^^typename T::service_type),
                    "cbot::remote<S>& is for a [[=cbot::single]] service: S has one instance per shard, take S&");
      return detail::remote_v<typename T::service_type>;
    } else if constexpr (std::same_as<T, tg::api>) {
      return *env_.api;
    } else if constexpr (std::same_as<T, jobs_t>) {
      if (!env_.jobs) throw config_error(std::format("{} needs the job scheduler, and the bot has no storage", owner));
      return *env_.jobs;
    } else if constexpr (std::same_as<T, storage::database>) {
      if (!env_.db) throw config_error(std::format("{} needs storage, and the bot has none", owner));
      return *env_.db;
    } else if constexpr (storage::is_role<T>) {
      if (!env_.storage) throw config_error(std::format("{} needs storage role \"{}\", and the bot has no storage", owner, T::name));
      auto& made = provided_[std::type_index(typeid(T))];  // one per shard, shared by the modules that ask
      if (!made) {
        try {
          made = std::make_shared<T>(*env_.storage);
        } catch (const std::exception& e) {
          throw config_error(std::format("{}: {}", owner, e.what()));
        }
      }
      return *static_cast<T*>(made.get());
    } else if constexpr (is_manager<T>) {
      if (!env_.managers) throw config_error(std::format("{} needs a manager, and the bot has no storage", owner));
      return env_.managers->template get<typename T::value_type>();
    } else {
      auto& made = provided_[std::type_index(typeid(T))];  // one per shard, shared by the modules that ask
      if (!made && env_.provided) made = env_.provided->make(std::type_index(typeid(T)));
      if (!made)
        throw config_error(std::format("{} needs {}: give it with bot.provide({}{{...}})", owner,
                                       std::meta::display_string_of(std::meta::dealias(^^T)),
                                       std::meta::display_string_of(std::meta::dealias(^^T))));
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
      else return resolve<P>(label<M>());
    } else {
      return resolve<P>(label<M>());
    }
  }

  // A module's (or a service's) config section, checked once per shard set.
  template <class M>
  const typename M::config& config() {
    constexpr bool svc = !service_name_of(^^M).empty();
    const std::string name(svc ? service_name_of(^^M) : module_name<M>());
    auto& slot = configs_[(svc ? "services." : "modules.") + name];
    if (!slot) {
      // checked as the bot's config is: every error with its path, CBOT__MODULES__<NAME>__<FIELD>
      // (CBOT__SERVICES__...) overrides, [[=cbot::range]] / required / secret; "enabled" is the app's
      // key, not the module's
      auto path = std::format("{}.{}", svc ? "services" : "modules", name);
      auto& secs = svc ? svc_sections_ : sections_;
      auto it = secs.find(name);
      auto r = check_config<typename M::config>(it == secs.end() ? std::string_view() : std::string_view(it->second),
                                                process_env(), path);
      if (!svc) std::erase(r.unknown, path + ".enabled");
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

  template <class S>
  void make_service() {
    if constexpr (is_single_service(^^S))
      if (env_.shard != 0) return;  // one, on shard 0; the others reach it through remote<S>
    constexpr auto c = detail::ctor_of(^^S);
    if constexpr (c == ^^void)
      std::get<svc_index_of<S>>(svcs_).v.emplace();
    else
      make_service_with<S>(std::make_index_sequence<std::meta::parameters_of(c).size()>());
    detail::t_service<S> = &*std::get<svc_index_of<S>>(svcs_).v;
  }
  template <class S, std::size_t... I>
  void make_service_with(std::index_sequence<I...>) {
    std::get<svc_index_of<S>>(svcs_).v.emplace(
        arg<S, typename[:std::meta::type_of(std::meta::parameters_of(detail::ctor_of(^^S))[I]):]>()...);
  }

  // Modules first (reverse order), then services (reverse order).
  void destroy() noexcept {
    template for (constexpr auto k : std::define_static_array(std::views::iota(std::size_t(0), order.size()))) {
      std::get<order[order.size() - 1 - k]>(mods_).reset();
    }
    template for (constexpr auto k : std::define_static_array(std::views::iota(std::size_t(0), svc_count))) {
      std::get<svc_count - 1 - k>(svcs_).reset();
    }
  }

  shard_env env_;
  std::map<std::string, std::string, std::less<>> sections_;
  std::map<std::string, std::string, std::less<>> svc_sections_;  // config "services"
  std::map<std::string, std::shared_ptr<void>> configs_;  // each module's config, alive as long as it
  std::map<std::type_index, std::shared_ptr<void>> provided_;  // what provide(obj) gave, copied for this shard
  std::vector<bool> enabled_ = std::vector<bool>(count);  // (std::array<bool, count> here: GCC 16 "Bad file data")
  services_t svcs_;  // before mods_: destroyed after them, also when a constructor throws
  modules_t mods_;
  std::optional<scope> runs_;  // the services' run(); made by the first one
};


// The modules' [[=cbot::on::job]] handlers on this shard's scheduler (cbot::bot and the test harness,
// once the shard's set is made): the jobs of each type run its module's method on their shard.
template <auto... Roots>
void register_module_jobs(shard_set<Roots...>& set, services& s) {
  if (!s.jobs) return;
  template for (constexpr auto m : shard_set<Roots...>::modules()) {
    using M = typename[:m:];
    template for (constexpr auto f : std::define_static_array(std::meta::members_of(m, std::meta::access_context::unchecked()))) {
      if constexpr (std::meta::is_function(f) && !detail::on_of(f).empty()) {
        if constexpr (detail::kind_of(detail::on_of(f)[0]) == kind::job) {
          using T = std::remove_cvref_t<typename[:std::meta::type_of(std::meta::parameters_of(f)[1]):]>;
          s.jobs->template on_job<T>([mod = set.template get<M>(), sp = &s](T v) { return detail::run_module_job<M, f, T>(mod, sp, std::move(v)); });
        }
      }
    }
  }
}

}  // namespace cbot::modules
