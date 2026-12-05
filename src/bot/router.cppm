export module cbot.bot.router;
import std;
import cbot.json;
import cbot.log;
import cbot.core;
import cbot.tg.api;
export import cbot.bot.context;
export import cbot.bot.filters;
export import cbot.bot.handler;

export namespace cbot::detail {
// The record of a button whose data is stored on the server, found by the router (spec D.5).
struct stored_record {
  std::string text;
};
}  // namespace cbot::detail

export namespace cbot {

// Command names are checked at compile time: 1..32 chars of [a-z0-9_].
struct command_name {
  std::string_view value;
  template <std::size_t N>
  consteval command_name(const char (&s)[N]) : value(s, N - 1) {
    if (value.empty() || value.size() > 32) throw "command name must be 1..32 characters";
    for (char c : value)
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
        throw "command name may only contain a-z, 0-9 and _";
  }
};

// The rules of cbot::app's modules (spec C.6), made at compile time. The router checks them first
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

class router;

// Continues the middleware chain (and finally the handler). Call it at most once.
class next {
 public:
  task<void> operator()() const;
  // Runs `mw` around `last` (a module's on::middleware around its handler).
  static task<void> around(context& c, const std::copyable_function<task<void>(context&, next)>& mw,
                           std::move_only_function<task<void>()> last);

 private:
  friend class router;
  struct chain {
    std::vector<std::copyable_function<task<void>(context&, next)>*> mw;
    // then the modules' on::middleware(everywhere) (switched-off modules skipped)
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

// Runs around updates: code before `co_await n()` on the way in, after it on the way out (an
// exception from the handler passes through); not calling n() stops the update.
// Copyable, like handlers (one copy per shard).
using middleware = std::copyable_function<task<void>(context&, next)>;

// Called once per update whose handler or middleware threw (instead of just logging it).
using error_handler = std::copyable_function<task<void>(context&, std::exception_ptr)>;

// "what()" of an exception_ptr, for error handlers.
std::string describe(std::exception_ptr e);

// Which rule handles an update: rules of the current FSM state first, then commands, then typed
// buttons (by the type id in the data), then the other rules in registration order (first match wins). command / on_text / on_media / on_state
// see new messages only; edits and channel posts go to on_edited / on_channel_post.
// Every registration takes an optional filter as its last argument.
class router {
 public:
  router();
  router(router&&) noexcept;
  router& operator=(router&&) noexcept;
  // Deep copy: rules, filters, middleware and handlers are copied, nothing is shared with `o`
  // (each shard dispatches through its own copy).
  router(const router& o);
  router& operator=(const router& o);
  inline router clone() const { return *this; }
  ~router();

  template <class Fn>
  inline router& command(command_name name, Fn f, predicate p = {}) {
    set_usage(std::string(name.value), detail::usage_parts<Fn>());
    return add_command(std::string(name.value), {}, make_command_handler(name.value, std::move(f)), std::move(p));
  }
  // Same, listed in the Telegram command menu and in /help.
  template <class Fn>
  inline router& command(command_name name, std::string description, Fn f, predicate p = {}) {
    set_usage(std::string(name.value), detail::usage_parts<Fn>());
    return add_command(std::string(name.value), std::move(description), make_command_handler(name.value, std::move(f)),
                       std::move(p));
  }
  template <class Fn>
  inline router& on_text(Fn f, predicate p = {}) {
    return add(F::new_message() && F::text() && std::move(p), make_handler(std::move(f)));
  }
  template <class Fn>
  inline router& on_media(Fn f, predicate p = {}) {
    return add(F::new_message() && any_media() && std::move(p), make_handler(std::move(f)));
  }
  template <class Fn>
  inline router& on_media(media_kind kind, Fn f, predicate p = {}) {
    return add(F::new_message() && F::media(kind) && std::move(p), make_handler(std::move(f)));
  }
  template <class Fn>
  inline router& on_callback(Fn f, predicate p = {}) {
    return add(F::callback() && std::move(p), make_handler(std::move(f)));
  }
  // Typed button data (keyboard::button(text, T{...})): f(context&, T). A button of an older schema
  // of T is answered "out of date" (cbot.button_stale) and not handed to f.
  template <class T, class Fn>
    requires std::invocable<Fn&, context&, T>
  router& on_callback(Fn f, predicate p = {});
  // Rules for a chat+user in `state` (c.state()); new messages only, unless `p` says otherwise
  // (F::callback() for buttons).
  template <enumeration E, class Fn>
  inline router& on_state(E state, Fn f, predicate p = {}) {
    add_state_key(json::enum_key(state), typeid(E).name());
    return add_state(json::enum_key(state), p.always() ? F::new_message() : std::move(p), make_handler(std::move(f)));
  }
  template <class Fn>
  inline router& on_edited(Fn f, predicate p = {}) {
    return add(F::update(&tg::update::edited_message) && std::move(p), make_handler(std::move(f)));
  }
  template <class Fn>
  inline router& on_channel_post(Fn f, predicate p = {}) {
    return add(F::update(&tg::update::channel_post) && std::move(p), make_handler(std::move(f)));
  }
  template <class Fn>
  inline router& on_inline(Fn f, predicate p = {}) {
    return add(F::update(&tg::update::inline_query) && std::move(p), make_handler(std::move(f)));
  }
  // Any update the filter accepts: on(F::update(&tg::update::my_chat_member), h).
  template <class Fn>
  inline router& on(predicate p, Fn f) {
    return add(std::move(p), make_handler(std::move(f)));
  }

  template <class M>
  inline router& use(M m) {
    static_assert(std::copy_constructible<M>, detail::not_copyable);
    return add_middleware(middleware(std::move(m)));
  }
  // Applies to every rule of this router (and of routers included into it).
  router& filter(predicate p);
  // `sub`'s rules join here, at this point of the order; its filter and middleware apply to them only.
  router& include(router sub);
  // A dialog the previous run left unfinished (the bot stopped while a handler waited in ask()):
  // h(cbot::interrupted_dialog, context&) -> task<> runs once per dialog at start, in a context of
  // its chat and user, before updates are taken; a hook that throws is logged; the dialog is
  // forgotten after it (storage spec 7.4). A dialog goes to its own hook only:
  //   b.on_dialog_interrupted("signup", h);                     // the command's dialog
  //   b.on_dialog_interrupted(cbot::dialog_name("order"), h);   // c.dialog_id("order") in a handler
  // (a module handler: [[=cbot::on_interrupted<&module::f>{}]]). Without one, the general hooks get
  // it, every one of them:
  //   b.on_dialog_interrupted(h);
  // Names are checked at start (check_dialog_hooks). No hook at all: forgotten silently.
  template <class H>
  inline router& on_dialog_interrupted(H h) {
    static_assert(std::copy_constructible<H>, detail::not_copyable);
    ++generation_;
    interrupted_.emplace_back(std::move(h));
    return *this;
  }
  template <class H>
  inline router& on_dialog_interrupted(std::string command, H h) {
    static_assert(std::copy_constructible<H>, detail::not_copyable);
    return add_dialog_hook(std::move(command), false, std::move(h));
  }
  template <class H>
  inline router& on_dialog_interrupted(dialog_name name, H h) {
    static_assert(std::copy_constructible<H>, detail::not_copyable);
    return add_dialog_hook(std::move(name.id), true, std::move(h));
  }
  // Runs the dialog's own hook, else the general ones (and the modules'); failures go to the log.
  task<void> report_interrupted(context& ctx, interrupted_dialog d);
  // A hook for a command the bot does not have, or a dialog_name equal to a command: std::logic_error.
  void check_dialog_hooks() const;

  template <class H>
  inline router& on_error(H h) {
    static_assert(std::copy_constructible<H>, detail::not_copyable);
    return set_error_handler(error_handler(std::move(h)));
  }

  // A command `name` that lists the commands with a description (theirs and the modules'), and with
  // an argument shows one command's usage: /help, /help ban (spec I.1). cbot::bot adds it at start
  // from config help_command unless the bot has its own command of that name.
  router& add_help(std::string name);

  // cbot::app: the static rules of its modules, checked before this router's own at every stage.
  inline void use_modules(const module_rules* m) noexcept {
    ++generation_;
    modules_ = m;
  }
  inline const module_rules* modules() const noexcept { return modules_; }
  // A command, button type or state handled both by a module and by this router: std::logic_error
  // naming both (between modules it is a compile error already).
  void check_module_clashes() const;

  // Commands addressed to another bot ("/cmd@other_bot") are not matched.
  void set_bot_username(std::string username);
  bool has_command(std::string_view name) const;
  // setMyCommands with every command registered with a description (modules' too, except those of
  // modules switched off in `shard_modules`).
  task<void> publish_commands(tg::api& api, void* shard_modules = nullptr);

  // Runs middleware and the matching rule; errors go to on_error (or the log), never out.
  task<void> dispatch(context& ctx);
  // A failure outside dispatch (a handler stopped for running out of time): on_error, or the log
  // and a "something went wrong" reply.
  task<void> report_failure(context& ctx, std::exception_ptr e);
  // A module's on::error(cbot::everywhere) takes this context's failures (its module switched on).
  inline bool module_error(context& ctx) const noexcept {
    return modules_ && modules_->error && (!modules_->enabled || modules_->enabled(ctx.env().modules, modules_->error_module));
  }
  // Same middleware and error handling, `last` instead of rule selection (the dispatcher: answers to ask()).
  task<void> dispatch(context& ctx, std::move_only_function<task<void>(context&)> last);
  // Rule selection and the rule's own middleware, without the root's middleware.
  task<void> route(context& ctx);
  inline const std::string& bot_username() const noexcept { return username_; }
  // Changes with every registration (tests: copy the router to shards only when it changed).
  inline std::uint64_t generation() const noexcept { return generation_; }

 protected:
  // A command whose name is only known at run time (cbot::bot's cancel command).
  router& add_command(std::string name, std::string description, handler h, predicate p);

 private:
  struct scope;
  struct rule;
  static predicate any_media();
  router& add_middleware(middleware m);
  router& set_error_handler(error_handler h);
  using interrupted_handler = std::copyable_function<task<void>(interrupted_dialog, context&)>;
  router& add_dialog_hook(std::string id, bool named, interrupted_handler h);
  router& add(predicate when, handler h);
  router& add_state(std::string key, predicate when, handler h);
  void add_state_key(std::string key, std::string type);
  void set_usage(std::string name, std::pair<std::string, std::string> usage);
  router& add_button(button_tag_t tag, std::string type, predicate when, handler h);
  void add_button_id(std::uint16_t id, std::string type);
  task<void> run_rule(rule& r, context& ctx);
  task<void> report(context& ctx, std::exception_ptr e);
  bool matches(const rule& r, const context& c) const;

  std::shared_ptr<scope> scope_;
  std::vector<std::shared_ptr<rule>> state_rules_, others_;
  std::unordered_map<std::string, std::vector<std::shared_ptr<rule>>> commands_;
  std::unordered_map<std::uint16_t, std::shared_ptr<rule>> buttons_;  // by button type id
  std::vector<std::pair<std::string, std::string>> descriptions_;
  std::map<std::string, std::pair<std::string, std::string>> usages_;  // command -> parameters, field help
  std::unordered_map<std::string, std::string> state_keys_;  // -> type, for clashes
  std::unordered_map<std::uint16_t, std::string> button_ids_;  // -> type, for clashes
  std::unordered_map<std::uint16_t, std::uint16_t> button_checks_;  // -> schema check
  error_handler on_error_;
  std::vector<interrupted_handler> interrupted_;  // general
  std::map<std::string, interrupted_handler, std::less<>> dialog_hooks_;  // a dialog's own, by name
  std::set<std::string, std::less<>> named_dialogs_;  // the names of dialog_hooks_ given by dialog_name
  const module_rules* modules_ = nullptr;
  std::string username_;
  std::uint64_t generation_ = 0;
};

template <class T, class Fn>
  requires std::invocable<Fn&, context&, T>
router& router::on_callback(Fn f, predicate p) {
  static_assert(button_data<T>, button_schema::error<T>());
  return add_button(button_tag<T>(), std::string(json::qualified_name<T>()), std::move(p),
                    [f = std::move(f)](context& c) mutable -> task<void> {
                      auto* stored = c.find<detail::stored_record>();
                      auto d = stored ? decode_stored<T>(stored->text) : decode_button<T>(c.callback()->data.value_or(""));
                      if (d.status == button_status::stale) {  // pressed under an older schema of T
                        log::info("out-of-date button for {}", json::qualified_name<T>());
                        co_await c.answer(c.tr("cbot.button_stale"));
                        co_return;
                      }
                      if (!d.value) {  // T's id but forged (a bad signature): the router answers the spinner
                        log::warn("rejected button data for {}", json::qualified_name<T>());
                        co_return;
                      }
                      co_await detail::deliver(c, [&] { return f(c, std::move(*d.value)); });
                    });
}

}  // namespace cbot
