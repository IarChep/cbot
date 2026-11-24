// cbot::app<Roots...> (spec C.1, C.8): the bot built from the modules found under the roots, with
// the whole simple API of cbot::bot next to them.
//   cbot::app<^^shop> b(cbot::load_config());
//   b.command("ping", [](cbot::context&) { return "pong"; });
//   return b.run();
export module cbot.modules;
import std;
export import cbot.app;
export import cbot.modules.scan;

export namespace cbot {

template <auto... Roots>
class app : public bot {
  static_assert(sizeof...(Roots) > 0, "cbot::app needs a root: cbot::app<^^your_namespace>");
  static_assert(modules::app_error<Roots...>().empty(), modules::app_error<Roots...>());

 public:
  // The modules in rule order (priority, then name).
  static constexpr std::span<const std::meta::info> module_list = modules::scan<Roots...>();

  using bot::bot;
};

}  // namespace cbot
