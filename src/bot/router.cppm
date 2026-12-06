export module cbot.bot.router;
import std;
import cbot.json;
import cbot.log;
import cbot.core;
import cbot.tg.api;
export import cbot.bot.context;
export import cbot.bot.filters;  // media_kind, kind_of, deep_link
export import cbot.bot.handler;  // command arguments of module handlers

export namespace cbot::detail {
// The record of a button whose data is stored on the server, found by the router (spec D.5).
struct stored_record {
  std::string text;
};
class router;
}  // namespace cbot::detail

export namespace cbot {

// The rules of cbot::bot's modules (spec C.6), made at compile time. The router checks them first
// at each stage of rule selection; an entry calls the module's method directly through a generated
// function (no std::function, no virtual call, no string search but a binary one over commands).
class next;

struct module_rules {
  using call_fn = task<void> (*)(void* shard_modules, context&);
  using check_fn = task<bool> (*)(void* shard_modules, context&);  // guards, one of them async
  using sync_check_fn = bool (*)(void* shard_modules, const context&);  // guards, all synchronous
  using match_fn = bool (*)(const context&);
  struct entry {
    std::string_view key;          // command name or state key, else ""
    std::uint16_t button = 0;      // button data type id
    std::uint16_t button_check = 0;  // and its schema check
    std::uint32_t module = 0;      // index in names
    match_fn match = nullptr;      // which updates (states and catch-all rules)
    check_fn check = nullptr;            // nullptr: no async guard
    sync_check_fn sync_check = nullptr;  // nullptr: no guard, or an async one (then `check`)
    call_fn call = nullptr;
    std::string_view description;  // a command's menu text
    std::string_view usage;        // a command's parameters: "<who> [hours]"
    std::string_view usage_help;   // its fields' help lines (struct arguments)
    std::string_view what;         // for messages: "catalog::show"
  };
  std::span<const entry> commands;  // sorted by key
  std::span<const entry> buttons;   // sorted by button id
  std::span<const entry> states;    // sorted by key
  std::span<const entry> others;    // catch-all rules in rule order
  std::span<const std::string_view> names;  // module names by index
  bool (*enabled)(void* shard_modules, std::uint32_t module) = nullptr;
  // Dialog hooks of modules, in module order: a handler's own (on_interrupted<&f>, `dialog` = its
  // name "module::method") and the general ones ([[=cbot::on_dialog_interrupted]], `dialog` = "").
  struct interrupted_entry {
    std::uint32_t module = 0;
    task<void> (*call)(void* shard_modules, context&, interrupted_dialog) = nullptr;
    std::string_view dialog;
  };
  std::span<const interrupted_entry> interrupted = {};
  // The modules' on::middleware(cbot::everywhere), in module order, and their one on::error(everywhere).
  struct everywhere_mw {
    std::uint32_t module = 0;
    task<void> (*call)(void* shard_modules, context&, next) = nullptr;
  };
  using error_fn = task<void> (*)(void* shard_modules, context&, std::exception_ptr);
  std::span<const everywhere_mw> middleware = {};
  error_fn error = nullptr;
  std::uint32_t error_module = 0;
};

// Continues the middleware chain (and finally the handler). Call it at most once.
class next {
 public:
  task<void> operator()() const;
  // Runs `mw` around `last` (a module's on::middleware around its handler).
  static task<void> around(context& c, std::copyable_function<task<void>(context&, next)>& mw,
                           std::move_only_function<task<void>()> last);

 private:
  friend class detail::router;
  struct chain {
    std::copyable_function<task<void>(context&, next)>* own = nullptr;  // next::around's
    // else the modules' on::middleware(everywhere) (switched-off modules skipped)
    std::span<const module_rules::everywhere_mw> module_mw = {};
    void* mods = nullptr;
    bool (*enabled)(void* shard_modules, std::uint32_t module) = nullptr;
    std::move_only_function<task<void>()> last;
    context* c;
  };
  inline next(chain& ch, std::size_t i, bool& called) : ch_(&ch), i_(i), called_(&called) {}
  static task<void> run(chain& ch, std::size_t i);
  chain* ch_;
  std::size_t i_;
  bool* called_;
};

// "what()" of an exception_ptr, for error handlers.
std::string describe(std::exception_ptr e);

}  // namespace cbot

export namespace cbot::detail {

// Which module rule takes an update (the dispatcher's, one per shard; not the user's API): the
// module rules of the current FSM state first, then commands (the modules', then the library's own:
// cancel, help), then typed buttons by the type id in their data, then the other module rules in
// rule order. Around the chosen handler: the modules' on::middleware(everywhere); a failure goes to
// the modules' on::error(everywhere), else to the log.
class router {
 public:
  using command_fn = std::copyable_function<task<void>(context&)>;

  // The library's own commands (cbot::bot's cancel command, help), checked after the modules'.
  router& add_command(std::string name, command_fn f);
  // A command `name` that lists the commands with a description, and with an argument shows one
  // command's usage: /help, /help ban (spec I.1). cbot::bot adds it from config help_command.
  router& add_help(std::string name);
  // A command `name` that leaves the FSM state: "cancelled", or "nothing to cancel" without one.
  // (A running ask() is ended by the dispatcher before routing.) cbot::bot adds it as cancel_command.
  router& add_cancel(std::string name);
  // The static rules of the bot's modules.
  inline void use_modules(const module_rules* m) noexcept { modules_ = m; }
  inline const module_rules* modules() const noexcept { return modules_; }
  // Commands addressed to another bot ("/cmd@other_bot") are not matched.
  void set_bot_username(std::string username);
  inline const std::string& bot_username() const noexcept { return username_; }
  bool has_command(std::string_view name) const;
  // setMyCommands with the modules' commands that have a description (not those of modules switched
  // off in `shard_modules`).
  task<void> publish_commands(tg::api& api, void* shard_modules = nullptr);

  // The module rules' middleware and the matching rule; errors go to on::error(everywhere) or the
  // log, never out.
  task<void> dispatch(context& ctx);
  // Same middleware and error handling, `last` instead of rule selection (the dispatcher: answers to ask()).
  task<void> dispatch(context& ctx, std::move_only_function<task<void>(context&)> last);
  // Rule selection, without the middleware.
  task<void> route(context& ctx);
  // A failure outside dispatch (a handler stopped for running out of time): on::error(everywhere),
  // or the log and a "something went wrong" reply.
  task<void> report_failure(context& ctx, std::exception_ptr e);
  // A dialog the previous run left (storage spec 7.4): its module handler's own hook, else the
  // modules' general ones; failures go to the log.
  task<void> report_interrupted(context& ctx, interrupted_dialog d);
  // A module's on::error(cbot::everywhere) takes this context's failures (its module switched on).
  inline bool module_error(context& ctx) const noexcept {
    return modules_ && modules_->error && (!modules_->enabled || modules_->enabled(ctx.env().modules, modules_->error_module));
  }

 private:
  task<void> report(context& ctx, std::exception_ptr e);

  std::unordered_map<std::string, command_fn> commands_;  // the library's own
  const module_rules* modules_ = nullptr;
  std::string username_;
};

}  // namespace cbot::detail
