// cbot::bot<Roots...> (phase 5 spec, part B): the one entry point. The bot is what the scan finds
// under the roots — modules, services, entities — with explicit steps:
//   cbot::config cfg = cbot::load_config(path);   // 1. the library's settings (checked, CBOT__A__B)
//   cbot::bot<^^shop> b(std::move(cfg));           // 2. the bot: checked at compile time, nothing runs yet
//   b.provide(my_cli_args);                        // 3. the user's own objects: const T& in constructors
//   return b.run();                                // 4. until Ctrl+C
// Every shard makes its own services and modules, in its own thread, before it takes updates, and
// stops them before its storage closes.
export module cbot.modules;
import std;
import cbot.core;
import cbot.bot.context;
import cbot.error;
import cbot.log;
export import cbot.app;
export import cbot.modules.tables;

export namespace cbot {

template <auto... Roots>
class bot : public detail::runtime {
  static_assert(sizeof...(Roots) > 0, "cbot::bot needs a root: cbot::bot<^^your_namespace>");
  static_assert(modules::app_error<Roots...>().empty(), modules::app_error<Roots...>());
  static_assert(modules::cycle_error<Roots...>().empty(), modules::cycle_error<Roots...>());
  static_assert(modules::services_error<Roots...>().empty(), modules::services_error<Roots...>());
  static_assert(modules::tables<Roots...>::clash.empty(), modules::tables<Roots...>::clash);

 public:
  using shard_modules = modules::shard_set<Roots...>;

  // The modules in rule order (priority, then name).
  static constexpr std::span<const std::meta::info> module_list = modules::scan<Roots...>();

  explicit bot(config cfg) : detail::runtime(std::move(cfg)) { install(); }
  explicit bot(std::string token) : detail::runtime(std::move(token)) { install(); }

  // The user's own object for the constructors of modules and services (const T& or T&): every shard
  // gets its own copy, made in the shard's thread before the services and modules. Before run().
  template <class T>
    requires std::copy_constructible<std::remove_cvref_t<T>>
  bot& provide(T obj) {
    provided_.template add<std::remove_cvref_t<T>>([o = std::move(obj)] { return o; });
    return *this;
  }
  // (old form, removed by plan 5a task 8) something a constructor takes, made by `factory()`
  template <class T, class F>
  bot& provide(F factory) {
    provided_.template add<T>(std::move(factory));
    return *this;
  }

  // Shard i's modules while the bot runs (i = shard_id() inside a handler), else nullptr.
  shard_modules* modules_of(std::size_t i) noexcept { return i < sets_.size() ? sets_[i].get() : nullptr; }

 private:
  void install() {
    modules::register_providers<Roots...>();  // storage providers found by the scan (spec 2)
    modules::register_collection_impls<Roots...>();  // and users' collection implementations
    use_modules(&modules::tables<Roots...>::rules);  // checked first at every stage of rule selection
    hooks_.prepare = [this](std::size_t n) {
      auto report = modules::check_texts<Roots...>(texts);  // spec I.2: translations against defaults
      if (!report.errors.empty()) {
        std::string list;
        for (auto& e : report.errors) list += "\n  " + e;
        throw config_error("module texts: translations do not match their default texts:" + list);
      }
      if (!report.missing.empty()) {
        std::string list;
        for (auto& m : report.missing) list += (list.empty() ? "" : ", ") + m;
        log::warn("module texts without a translation: {}", list);
      }
      log::info("{}", modules::found_report<Roots...>());  // spec C.8: a forgotten import shows here
      sets_.clear();
      sets_.resize(n);  // before the shards start: each then touches only its own slot
    };
    hooks_.start = [this](std::size_t i, services& s) -> task<void> {
      auto steps = modules::entity_openers<Roots...>(*s.managers);  // entities first: a schema error stops the start
      steps.emplace_back([this, i, &s] {
        sets_[i] = std::make_unique<shard_modules>(modules::shard_env{.shard = i,
                                                                      .api = &s.api,
                                                                      .db = s.db,
                                                                      .storage = s.storage,
                                                                      .managers = s.managers,
                                                                      .bot = this,
                                                                      .modules_json = settings().modules.text,
                                                                      .services_json = settings().services.text,
                                                                      .provided = &provided_});
        s.modules = sets_[i].get();  // the router finds this shard's modules here
        modules::register_module_jobs(*sets_[i], s);  // the modules' on::job handlers on this shard
        return sets_[i]->start();
      });
      return modules::detail::run_steps(std::move(steps));
    };
    hooks_.stop = [this](std::size_t i) -> task<void> { return stop_and_drop(i); };
  }

  task<void> stop_and_drop(std::size_t i) {
    std::vector<modules::detail::step> steps;
    steps.emplace_back([this, i] { return sets_[i]->stop(); });
    steps.emplace_back([this, i] {
      sets_[i].reset();  // the modules go before the shard's storage
      return modules::detail::run_steps({});
    });
    return modules::detail::run_steps(std::move(steps));
  }

  modules::providers provided_;
  std::vector<std::unique_ptr<shard_modules>> sets_;
};

}  // namespace cbot
