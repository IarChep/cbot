// Bot modules (spec part C): annotations, compile-time rules, scan, injection, dispatch tables.
import std;
import cbot.testing;
import cbot;
import cbot.test.modfix;
import cbot.testing.bot;
import cbot.testing.harness;
import cbot.storage.providers.builtin;
import cbot.storage.roles;

using namespace cbot;

// ---- task 10: injection, per-shard instances, start/stop, module config ----
namespace mgr {  // a module that takes a manager; the entity is found by the scan (plan 4d task 6)
struct [[=cbot::entity("mod_points")]] points {
  [[=cbot::key]] std::int64_t id = 0;
  int n = 0;
};
struct [[=cbot::module("pts")]] pts {
  cbot::manager<points>& m;
  explicit pts(cbot::manager<points>& mm) : m(mm) {}
  [[=cbot::on::command("same")]] std::string same(context& c) { return &m == &c.manager<points>() ? "same manager" : "another manager"; }
};
}  // namespace mgr

namespace di {
std::vector<std::string> g_log;
struct counter {
  int n = 0;
};
struct [[=cbot::module("zeta")]] zeta {
  struct config {
    [[=cbot::range(1, 100)]] int size = 3;
  };
  const config& cfg;
  counter& cnt;  // also asked for by alpha: one object per shard for both
  zeta(const config& c, counter& n) : cfg(c), cnt(n) { g_log.push_back("make zeta"); }
  task<> start();
  task<> stop();
};
struct [[=cbot::module("alpha")]] alpha {  // sorted first, made second: it needs zeta
  zeta& z;
  tg::api& api;
  counter& cnt;
  alpha(zeta& zz, tg::api& a, counter& c) : z(zz), api(a), cnt(c) { g_log.push_back("make alpha"); }
  task<> start();
  task<> stop();
};
task<> zeta::start() {
  g_log.push_back("start zeta");
  co_return;
}
task<> zeta::stop() {
  g_log.push_back("stop zeta");
  co_return;
}
task<> alpha::start() {
  g_log.push_back("start alpha");
  co_return;
}
task<> alpha::stop() {
  g_log.push_back("stop alpha");
  co_return;
}
}  // namespace di

// ---- task 11: dispatch tables ----
namespace dm {
std::vector<std::string> g_seen;
struct page {
  [[=cbot::range(1, 99)]] int n;
};
enum class mode { asking };

struct [[=cbot::module("shop"), =cbot::priority(1)]] shop {
  [[=cbot::on::command("buy", "Buy something")]] std::string buy(context&, std::string what) { return "bought " + what; }
  [[=cbot::on::button]] std::string show(context&, page p) { return std::format("page {}", p.n); }
  [[=cbot::on::command("ask")]] task<> ask(context& c);
  [[=cbot::on::command("menu")]] task<> menu(context& c);
  task<> quiz_lost(context& c, interrupted_dialog d);  // declared before the handler that names it
  [[=cbot::on::command("quiz"), =cbot::on_interrupted<&shop::quiz_lost>{}]] task<> quiz(context& c);
  [[=cbot::on::state(mode::asking)]] task<> asked(context& c);
  [[=cbot::on::text]] std::string any(context&) { return "shop text"; }  // priority 1: before admin's
  [[=cbot::on::middleware]] task<> around(context& c, next n);
  [[=cbot::on_dialog_interrupted]] task<> lost(context& c, interrupted_dialog d);
};
struct grant_args {
  [[=cbot::help("who gets it")]] std::int64_t who;
  [[=cbot::range(1, 10)]] std::optional<int> level;
};
struct [[=cbot::module("admin")]] admin {
  [[=cbot::on::command("grant", "Grant a level")]] std::string grant(context&, grant_args a) {
    return std::format("granted {} {}", a.who, a.level.value_or(1));
  }
  bool ok(const context& c) const { return c.has_user() && c.user().id == 7; }
  [[=cbot::on::command("ban"), =cbot::guard<&admin::ok>{}]] std::string ban(context&, std::int64_t who) {
    return std::format("banned {}", who);
  }
  [[=cbot::on::command("boom")]] void boom(context&) { throw std::runtime_error("boom"); }
  [[=cbot::on::command("nap"), =cbot::timeout(std::chrono::milliseconds(50))]] task<> nap(context& c);
  [[=cbot::on::text]] std::string any(context&) { return "admin text"; }
  [[=cbot::on::error]] task<> failed(context& c, std::exception_ptr e);
};
task<> shop::ask(context& c) { co_await c.state().set(mode::asking); }
task<> shop::menu(context& c) { co_await c.reply("menu", tg::keyboard{}.button("Five", page{5}).button("Six", page{6})); }
task<> shop::quiz(context& c) {
  auto a = co_await c.ask("2+2?");
  co_await c.reply("you said " + a);
}
task<> shop::asked(context& c) {
  co_await c.state().clear();
  co_await c.reply("asked");
}
task<> shop::around(context& c, next n) {
  g_seen.push_back("in");
  co_await n();
  g_seen.push_back("out");
  (void)c;
}
task<> shop::lost(context& c, interrupted_dialog d) { co_await c.reply("shop lost " + d.name); }
task<> shop::quiz_lost(context& c, interrupted_dialog d) { co_await c.reply("quiz lost " + d.name); }
task<> admin::failed(context& c, std::exception_ptr e) { co_await c.reply("admin failed: " + describe(e)); }
task<> admin::nap(context& c) {
  co_await sleep(std::chrono::seconds(5));
  co_await c.reply("woke up");
}
}  // namespace dm

// ---- task 13: module texts ----
namespace tx {
struct [[=cbot::module("cat")]] cat {
  struct texts {
    std::string_view title = "Catalog: {} books";
    std::string_view empty = "Nothing found";
  };
  [[=cbot::on::command("cat")]] std::string show(context& c) { return c.tr(&texts::title, 3); }
  [[=cbot::on::command("none")]] std::string none(context& c) { return c.tr(&texts::empty); }
};
}  // namespace tx

namespace twice {  // two modules with one command, one button type, one state
enum class st { s };
struct data {
  bool b;
};
struct [[=cbot::module("one")]] one {
  [[=cbot::on::command("go")]] void go(context&) {}
  [[=cbot::on::button]] void press(context&, data) {}
  [[=cbot::on::state(st::s)]] void in(context&) {}
};
struct [[=cbot::module("two")]] two {
  [[=cbot::on::command("go")]] void go(context&) {}
};
struct [[=cbot::module("three")]] three {
  [[=cbot::on::button]] void press(context&, data) {}
};
}  // namespace twice
namespace twice_state {
enum class st { s };
struct [[=cbot::module("a")]] a {
  [[=cbot::on::state(st::s)]] void in(context&) {}
};
struct [[=cbot::module("b")]] b {
  [[=cbot::on::state(st::s)]] void in(context&) {}
};
}  // namespace twice_state

// ---- storage plan task 18: roles as constructor parameters, the static binding ----
namespace rl {
struct seen {
  std::size_t shard;
  void* config_db;  // storage::database of role "cache"
  void* static_db;  // storage::static_database<memory_provider> of role "cache"
};
std::mutex g_m;
std::vector<seen> g_seen, g_twin;
struct [[=cbot::module("cacher")]] cacher {
  storage::role<"cache">& any;
  storage::role<"cache", storage::memory_provider>& mem;
  cacher(storage::role<"cache">& a, storage::role<"cache", storage::memory_provider>& m) : any(a), mem(m) {
    std::lock_guard l(g_m);
    g_seen.push_back({shard_id(), &a.db(), &m.db()});
  }
};
struct [[=cbot::module("twin")]] twin {  // asks for the same role: the same object on its shard
  storage::role<"cache", storage::memory_provider>& mem;
  explicit twin(storage::role<"cache", storage::memory_provider>& m) : mem(m) {
    std::lock_guard l(g_m);
    g_twin.push_back({shard_id(), nullptr, &m.db()});
  }
};
}  // namespace rl
namespace rl_unknown {
struct [[=cbot::module("lost")]] lost {
  explicit lost(storage::role<"nope">&) {}
};
}  // namespace rl_unknown
namespace rl_wrong {
struct [[=cbot::module("wrong")]] wrong {
  explicit wrong(storage::role<"cache", storage::redis_provider>&) {}
};
}  // namespace rl_wrong

namespace cyc {
struct b_mod;
struct [[=cbot::module("a")]] a_mod {
  explicit a_mod(b_mod&);
};
struct [[=cbot::module("b")]] b_mod {
  explicit b_mod(a_mod&);
};
}  // namespace cyc

namespace {

consteval bool contains(std::string_view s, std::string_view part) {
  for (std::size_t i = 0; i + part.size() <= s.size(); ++i)
    if (s.substr(i, part.size()) == part) return true;
  return false;
}

// ---- task 8: rules ----

struct open_book {
  [[=cbot::range(1, 1'000'000)]] std::int32_t book;
};
enum class browse { search };
bool is_admin(const context&) { return true; }

struct [[=cbot::module("catalog")]] good {
  struct config {
    int page_size = 10;
  };
  good() = default;
  bool mine(const context&) const { return true; }  // declared before the guard that names it
  [[=cbot::on::command("catalog", "Book catalog")]] task<> open(context& c);
  [[=cbot::on::command("find")]] std::string find(context& c, std::string query, std::optional<int> page);
  [[=cbot::on::button]] task<> show(context& c, open_book b);
  [[=cbot::on::state(browse::search)]] void search(context& c);
  [[=cbot::on::text]] task<std::string> any_text(context& c);
  [[=cbot::on::media(media_kind::photo)]] task<> photo(context& c);
  [[=cbot::on::update(&tg::update::my_chat_member)]] task<> member(context& c);
  [[=cbot::on::command("ban"), =cbot::guard<&is_admin>{}, =cbot::guard<&good::mine>{}]] task<> ban(context& c, std::int64_t who);
  [[=cbot::on::middleware]] task<> around(context& c, next n);
  [[=cbot::on::error]] task<> failed(context& c, std::exception_ptr e);
  task<> start();
  task<> stop();
  static constexpr int limit = 5;  // constant statics are fine

 private:
  int state_ = 0;  // per-shard state
};
static_assert(modules::rules_error<good>().empty(), modules::rules_error<good>());
static_assert(modules::module_name<good>() == "catalog");

struct not_a_module {};
struct [[=cbot::module("Bad")]] bad_name {};
struct [[=cbot::module("two")]] two_on {
  [[=cbot::on::command("a"), =cbot::on::text]] task<> f(context& c);
};
struct [[=cbot::module("btn")]] bad_button {
  [[=cbot::on::button]] task<> show(context& c, int a, int b);
};
struct [[=cbot::module("nobtn")]] not_button_data {
  [[=cbot::on::button]] task<> show(context& c, std::string_view s);
};
struct [[=cbot::module("ctx")]] no_context {
  [[=cbot::on::text]] task<> f(int);
};
struct [[=cbot::module("ret")]] bad_return {
  [[=cbot::on::text]] int f(context& c);
};
struct [[=cbot::module("args")]] text_with_args {
  [[=cbot::on::text]] task<> f(context& c, int x);
};
struct [[=cbot::module("cmdarg")]] bad_command_arg {
  [[=cbot::on::command("x")]] task<> f(context& c, std::vector<int> v);
};
struct [[=cbot::module("stat")]] mutable_static {
  static int counter;
};
struct [[=cbot::module("ctors")]] two_ctors {
  two_ctors(int);
  two_ctors(double);
};
struct [[=cbot::module("start")]] bad_start {
  task<> start(int);
};
struct [[=cbot::module("cfg")]] bad_config {
  struct config {
    config(int);
  };
};
struct [[=cbot::module("priv")]] private_handler {
 private:
  [[=cbot::on::text]] task<> f(context& c);
};
struct [[=cbot::module("mw")]] bad_middleware {
  [[=cbot::on::middleware]] task<> f(context& c);
};
struct [[=cbot::module("lost")]] bad_interrupted {
  [[=cbot::on_dialog_interrupted]] task<> lost(context& c);
};
struct [[=cbot::module("lost2")]] bad_own_interrupted {
  task<> gone(context& c);
  [[=cbot::on::command("q"), =cbot::on_interrupted<&bad_own_interrupted::gone>{}]] task<> q(context& c);
};
struct [[=cbot::module("grd")]] bad_guard {
  [[=cbot::on::text, =cbot::guard<&open_book::book>{}]] task<> f(context& c);
};

static_assert(contains(modules::rules_error<not_a_module>(), "[[=cbot::module"));
static_assert(contains(modules::rules_error<bad_name>(), "[a-z0-9_]"));
static_assert(contains(modules::rules_error<two_on>(), "handler 'f': more than one cbot::on::"));
static_assert(contains(modules::rules_error<bad_button>(), "module 'btn': handler 'show': on::button handler takes (context&, T)"));
static_assert(contains(modules::rules_error<bad_button>(), "got (context&, int, int)"));
static_assert(contains(modules::rules_error<not_button_data>(), "button data"));
static_assert(contains(modules::rules_error<no_context>(), "context&"));
static_assert(contains(modules::rules_error<bad_return>(), "returns"));
static_assert(contains(modules::rules_error<text_with_args>(), "takes (context&)"));
static_assert(contains(modules::rules_error<bad_command_arg>(), "command arguments"));
static_assert(contains(modules::rules_error<mutable_static>(), "cbot::shared<T>"));
static_assert(contains(modules::rules_error<two_ctors>(), "one constructor"));
static_assert(contains(modules::rules_error<bad_start>(), "start()"));
static_assert(contains(modules::rules_error<bad_own_interrupted>(),
                       "module 'lost2': handler 'q': on_interrupted<&f>: f takes (context&, interrupted_dialog) and returns task<>"));
static_assert(contains(modules::rules_error<bad_interrupted>(),
                       "module 'lost': 'lost': on_dialog_interrupted takes (context&, interrupted_dialog) and returns task<>"));
static_assert(contains(modules::rules_error<bad_config>(), "config"));
static_assert(contains(modules::rules_error<private_handler>(), "public"));
static_assert(contains(modules::rules_error<bad_middleware>(), "(context&, next)"));
static_assert(contains(modules::rules_error<bad_guard>(), "guard"));
static_assert(!modules::valid_module<bad_button> && modules::valid_module<good>);

// ---- task 9: scan ----

consteval std::string names(std::span<const std::meta::info> ms) {
  std::string out;
  for (auto m : ms) out += std::string(out.empty() ? "" : ",") + modules::detail::str(modules::module_name_of(m));
  return out;
}
static_assert(names(modules::scan<^^fx>()) == "aaa_first,admin,notes", "priority first, then names; disabled left out");
static_assert(names(modules::scan<^^fx::admin, ^^fx::notes>()) == "admin,notes", "a namespace and a class as roots");
static_assert(modules::scan_error<^^fx>().empty());
static_assert(contains(modules::scan_error<^^fx, ^^fx2>(), "fx::notes") && contains(modules::scan_error<^^fx, ^^fx2>(), "fx2::dup"),
              "two modules named notes: both named in the error");
static_assert(contains(modules::scan_error<^^fx, cbot::expect_modules(2)>(), "expected 2 modules, found 3: aaa_first, admin, notes"));
static_assert(modules::scan_error<^^fx, cbot::expect_modules(3)>().empty());
static_assert(contains(modules::scan_error<^^::>(), "global namespace"));
static_assert(contains(modules::scan_error<^^fx::plain_helper>(), "not a module"));
static_assert(modules::scan_error<^^fx::early>().empty(), "one class as the only root");
static_assert(modules::app_error<^^fx>().empty());
static_assert(std::derived_from<cbot::bot<^^fx>, cbot::detail::runtime> && cbot::bot<^^fx>::module_list.size() == 3);

static_assert(contains(modules::tables<^^twice>::clash, "command 'go' is handled by two modules: one::go and two::go"),
              "Review Focus 3: two modules with one command");
static_assert(contains(modules::tables<^^twice::one, ^^twice::three>::clash, "button type"),
              "two modules with one button type");
static_assert(contains(modules::tables<^^twice_state>::clash, "state"), "two modules with one state");
static_assert(contains(modules::cycle_error<^^cyc>(), "cycle: a -> b -> a"),
              "a cycle between modules is named");

void injection() {
  testing::fake_bot fb;
  modules::providers prov;
  prov.add<di::counter>([] { return di::counter{7}; });
  auto env = [&](std::string json, const modules::providers* p) {
    return modules::shard_env{.shard = 0, .api = &fb.env().api, .db = &fb.db(), .bot = nullptr, .modules_json = std::move(json), .provided = p};
  };
  di::g_log.clear();
  {
    modules::shard_set<^^di> set(env(R"({"zeta":{"size":9}})", &prov));
    fb.run(set.start());
    fb.run(set.stop());
    auto* a = set.get<di::alpha>();
    expect(a && &a->z == set.get<di::zeta>() && a->z.cfg.size == 9 && a->cnt.n == 7 && &a->api == &fb.env().api,
           "alpha gets this shard's zeta, zeta its config, the api and the provided counter");
    expect(a && &a->cnt == &set.get<di::zeta>()->cnt, "two modules that ask for a provided type share this shard's object");
  }
  std::vector<std::string> want{"make zeta", "make alpha", "start zeta", "start alpha", "stop alpha", "stop zeta"};
  expect(di::g_log == want, "dependencies first; stop in reverse order");
  {
    modules::shard_set<^^di> set(env(R"({"alpha":{"enabled":false}})", &prov));
    expect(!set.get<di::alpha>() && set.get<di::zeta>() && set.get<di::zeta>()->cfg.size == 3,
           "a switched-off module is not made; no section: config defaults");
  }
  expect_throws<config_error>([&] { modules::shard_set<^^di> set(env(R"({"zeta":{"enabled":false}})", &prov)); },
                              "switching off a module another needs");
  expect_throws<config_error>([&] { modules::shard_set<^^di> set(env("", nullptr)); }, "a dependency nobody provides");
  expect_throws<config_error>([&] { modules::shard_set<^^di> set(env(R"({"zeta":{"size":"big"}})", &prov)); },
                              "a module config that does not parse");
  auto module_error = [&](std::string json) {
    try {
      modules::shard_set<^^di> set(env(std::move(json), &prov));
    } catch (const config_error& e) {
      return std::string(e.what());
    }
    return std::string();
  };
  auto e = module_error(R"({"zeta":{"size":500}})");
  expect(e.contains("modules.zeta.size: 500 is out of range 1..100"), "a module's config is checked with its path: " + e);
  e = module_error(R"({"zeta":{"size":"big"}})");
  expect(e.contains("modules.zeta.size: expected integer"), "a module's config error names its path: " + e);
}

// ---- plan 5a task 3: middleware and errors for every handler (everywhere) ----
namespace ew {
std::mutex g_mx;
std::vector<std::string> g_log;
std::atomic<int> g_errors{0};
void note(std::string s) {
  std::lock_guard l(g_mx);
  g_log.push_back(std::move(s));
}
struct [[=cbot::module("ew_outer"), =cbot::priority(1)]] outer {
  [[=cbot::on::middleware(cbot::everywhere)]] task<> mw(context& c, next n);
};
struct [[=cbot::module("ew_inner")]] inner {
  [[=cbot::on::middleware(cbot::everywhere)]] task<> mw(context& c, next n);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
};
struct [[=cbot::module("ew_own")]] own {
  [[=cbot::on::middleware]] task<> mine(context& c, next n);
  [[=cbot::on::command("own")]] std::string own_cmd(context&) {
    note("handler");
    return "own";
  }
  [[=cbot::on::command("boom")]] std::string boom(context&) { throw std::runtime_error("boom"); }
  [[=cbot::on::command("again")]] std::string again(context&) { throw std::runtime_error("again"); }
  [[=cbot::on::command("name")]] task<> name(context& c);
};
struct [[=cbot::module("ew_plain")]] plain {
  [[=cbot::on::command("plain")]] std::string go(context&) {
    note("handler");
    return "plain";
  }
};
task<> outer::mw(context&, next n) {
  note("mw1");
  co_await n();
}
task<> inner::mw(context&, next n) {
  note("mw0");
  co_await n();
}
task<> inner::failed(context& c, std::exception_ptr e) {
  g_errors.fetch_add(1);
  if (describe(e).contains("again")) throw std::runtime_error("the error handler failed too");
  co_await c.reply("everywhere: " + describe(e));
}
task<> own::mine(context&, next n) {
  note("own");
  co_await n();
}
task<> own::name(context& c) {
  auto a = co_await c.ask("name?");
  co_await c.reply("hi " + a);
}
}  // namespace ew

void everywhere_tests() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    testing::harness<^^ew> t({.threads = n});
    ew::g_log.clear();
    t.user(1).send("/own");
    expect(ew::g_log == std::vector<std::string>{"mw1", "mw0", "own", "handler"},
           std::format("N={}: everywhere middleware by priority, then the module's own, then the handler", n));
    ew::g_log.clear();
    t.user(1).send("/plain");
    expect(ew::g_log == std::vector<std::string>{"mw1", "mw0", "handler"}, std::format("N={}: everywhere middleware on another module's handler", n));
    ew::g_errors = 0;
    expect(t.user(2).send("/boom").size() > 0 && t.replied("everywhere: boom") && ew::g_errors == 1,
           std::format("N={}: a failure no module's own on::error took goes to on::error(everywhere)", n));
    t.user(2).send("/again");
    expect(ew::g_errors == 2 && t.user(2).send("/plain").size() > 0 && t.replied("plain"),
           std::format("N={}: on::error(everywhere) failing itself: logged, the bot goes on", n));
    t.user(3).send("/name");
    ew::g_log.clear();
    t.user(3).send("Ann");
    expect(t.replied("hi Ann") && ew::g_log.size() >= 2 && ew::g_log[0] == "mw1" && ew::g_log[1] == "mw0",
           std::format("N={}: the answer to ask() passes the everywhere middleware", n));
  }
}

bool replied(const std::vector<testing::sent>& out, std::string_view text) {
  return std::ranges::any_of(out, [&](auto& s) { return s.json.contains(text); });
}

void dispatch() {
  using rules = modules::tables<^^dm>;
  static_assert(rules::clash.empty());
  static_assert(rules::commands.size() == 8 && rules::buttons.size() == 1 && rules::states.size() == 1 && rules::others.size() == 2);
  for (std::string json : {std::string(), std::string(R"({"admin":{"enabled":false}})")}) {
    bool admin_on = json.empty();
    testing::fake_bot fb;
    modules::shard_set<^^dm> set(modules::shard_env{.api = &fb.env().api, .db = &fb.db(), .modules_json = json});
    fb.routes().use_modules(&rules::rules);
    fb.routes().command("ping", [](context&) { return "pong"; });
    fb.configure([&](services& sv) { sv.modules = &set; });
    dm::g_seen.clear();
    expect(replied(fb.text("/buy milk"), "bought milk"), "module command with an argument");
    expect(dm::g_seen == std::vector<std::string>{"in", "out"}, "the module's middleware wraps its handler");
    expect(replied(fb.text("/buy"), "/buy <what>"), "missing argument: usage from the parameter names");
    expect(replied(fb.press(encode_button(dm::page{5})), "page 5"), "module button");
    expect(replied(fb.text("hello"), "shop text"), "catch-all rules by priority");
    fb.text("/ask");
    expect(replied(fb.text("anything"), "asked"), "module FSM state");
    expect(replied(fb.text("/ping"), "pong"), "the simple API next to the modules");
    expect(replied(fb.text("/ban 3", 1, 7), admin_on ? "banned 3" : "shop text"), "guard passes (or the module is off)");
    expect(replied(fb.text("/ban 3", 1, 1), "shop text"), "guard refuses: selection goes on, as with a filter");
    expect(replied(fb.text("/boom"), admin_on ? "admin failed: boom" : "shop text"), "the module's on::error");
    if (admin_on) {
      auto napped = fb.text("/nap");
      expect(!replied(napped, "woke up") && replied(napped, "went wrong"), "[[=cbot::timeout]] stops a module handler");
      expect(replied(fb.text("/grant 5 3"), "granted 5 3"), "module command with struct arguments");
      auto u = fb.text("/grant 5 30");
      expect(replied(u, "/grant <who> [level]") && replied(u, "who gets it"), "struct usage with field help (range)");
    }
    fb.routes().add_help("help");
    auto h = fb.text("/help");
    expect(replied(h, "/buy") && replied(h, "Buy something") && replied(h, "/grant") == admin_on,
           "/help lists module commands, not those of a switched-off module");
    expect(replied(fb.text("/help buy"), "/buy <what>"), "/help <module command>");
  }
  {  // the bot's filter() applies to module rules as to its own (found by a security review)
    testing::fake_bot fb;
    modules::shard_set<^^dm> set(modules::shard_env{.api = &fb.env().api, .db = &fb.db()});
    fb.routes().use_modules(&rules::rules);
    fb.routes().filter(F::from(7));
    fb.configure([&](services& sv) { sv.modules = &set; });
    expect(!replied(fb.text("/buy milk", 1, 1), "bought"), "filter refuses user 1: no module rule runs");
    expect(replied(fb.text("/buy milk", 1, 7), "bought milk"), "filter lets user 7 through");
  }
  testing::fake_bot clash;
  clash.routes().use_modules(&rules::rules);
  clash.routes().command("buy", [](context&) { return "mine"; });
  expect_throws<std::logic_error>([&] { clash.routes().check_module_clashes(); }, "a module and the simple API with one command");
}

void texts() {
  static_assert(modules::text_key<&tx::cat::texts::title>() == "cat.title", modules::text_key<&tx::cat::texts::title>());
  testing::fake_bot fb;
  modules::shard_set<^^tx> set(modules::shard_env{.api = &fb.env().api, .db = &fb.db()});
  fb.routes().use_modules(&modules::tables<^^tx>::rules);
  i18n tr;
  tr.add("ru", "cat.title", "Каталог: {} книг");
  fb.configure([&](services& sv) {
    sv.modules = &set;
    sv.texts = &tr;
  });
  expect(replied(fb.text("/cat"), "Catalog: 3 books"), "the default text, formatted");
  expect(replied(fb.text("/none"), "Nothing found"), "a text without arguments");
  fb.language("ru");
  expect(replied(fb.text("/cat"), "Каталог: 3 книг"), "a translation by the user's language");
  expect(replied(fb.text("/none"), "Nothing found"), "no translation: the default");

  auto ok = modules::check_texts<^^tx>(tr);
  expect(ok.errors.empty() && ok.missing.size() == 1 && ok.missing[0].contains("cat.empty"), "start check: one missing translation");
  i18n bad;
  bad.add("ru", "cat.title", "Каталог");  // the placeholder is lost
  bad.add("de", "cat.empty", "Nichts {}");  // a placeholder too many
  auto r = modules::check_texts<^^tx>(bad);
  expect(r.errors.size() == 2 && std::ranges::any_of(r.errors, [](auto& e) { return e.contains("ru") && e.contains("cat.title"); }),
         "start check: placeholders differ from the default text");
}

void managers() {
  {
    testing::harness<^^mgr> t;
    t.user(3).send("/same");
    expect(t.replied("same manager"), "a module's cbot::manager<E>& is this shard's c.manager<E>()");
  }
  auto file = std::filesystem::temp_directory_path() / std::format("cbot-mgr-{}.db", std::random_device{}());
  auto wipe = [&] {
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
  };
  wipe();
  {
    testing::harness<^^mgr> t({.storage = "sqlite:" + file.string()});
    auto n = t.bot().run(t.bot().db().one<std::int64_t>("SELECT count(*) FROM cbot_mod_points"));
    expect(n == 0, "an entity found by the scan is opened at start: its table is there");
  }
  wipe();
  {
    cbot::event_loop loop;
    auto role = loop.run(storage::open_role("sqlite:" + file.string()));
    (void)loop.run(role.sql()->query("CREATE TABLE cbot_mod_points(id INTEGER PRIMARY KEY, n TEXT NOT NULL, expires_at INTEGER, version INTEGER NOT NULL)"));
  }
  expect_throws<config_error>([&] { testing::harness<^^mgr> t({.storage = "sqlite:" + file.string()}); },
                              "an entity whose table does not match its type: a start error");
  wipe();
}

void bench() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    testing::harness<^^dm> t({.threads = n});
    t.bot().routes().command("ping", [](context&) { return "pong"; });
    t.user(1).send("/buy milk");
    expect(t.replied("bought milk"), std::format("harness N={}: a module command", n));
    t.user(2).press(dm::page{7});
    expect(t.replied("page 7"), "harness: a press by data");
    t.user(3).send("/menu");
    t.user(3).press("Six");
    expect(t.replied("page 6"), "harness: a press by the button's text");
    t.user(4).send("/ping");
    expect(t.replied("pong"), "harness: the simple API next to the modules");
    std::set<dm::shop*> shops;
    for (std::size_t i = 0; i < n; ++i) shops.insert(t.modules(i).get<dm::shop>());
    expect(shops.size() == n, "one instance of a module per shard");
    t.bot().run(t.bot().data().dialogs->put({9, 9}, dialog_mark{"shop::quiz", 1}));
    t.bot().run(t.bot().data().dialogs->put({10, 10}, dialog_mark{"shop::gone", 1}));
    auto lost = t.bot().interrupted_dialogs();
    expect(lost.size() == 2 && std::ranges::any_of(lost, [](auto& s) { return s.json.contains("quiz lost shop::quiz"); }),
           "harness: a module handler's own on_interrupted<&f>");
    expect(std::ranges::any_of(lost, [](auto& s) { return s.json.contains("shop lost shop::gone"); }),
           "harness: a module's on_dialog_interrupted gets the dialogs without their own hook");
  }
  testing::harness<^^dm> t({.threads = 1, .virtual_time = true});
  t.user(5).send("/quiz");
  expect(t.replied("2+2?"), "harness: a dialog asks");
  t.advance(std::chrono::minutes(11));  // dialog_timeout is 10 min
  t.user(5).send("4");
  expect(t.replied("shop text") && !t.replied("you said"), "virtual time: the dialog expired, the text goes to the rules");
}

}  // namespace

template <auto Root>
std::string start_error() {
  try {
    testing::harness<Root> h({.threads = 1});
  } catch (const config_error& e) {
    return e.what();
  }
  return "";
}

void roles() {
  {
    testing::harness<^^rl> t({.threads = 4});
    std::set<std::size_t> shards;
    std::set<void*> configs, statics;
    for (auto& s : rl::g_seen) shards.insert(s.shard), configs.insert(s.config_db), statics.insert(s.static_db);
    expect(rl::g_seen.size() == 4 && shards.size() == 4 && configs.size() == 4 && statics.size() == 4,
           std::format("role<\"cache\">& and role<\"cache\", memory_provider>&: an object per shard ({} modules)", rl::g_seen.size()));
    bool same = rl::g_twin.size() == 4;
    for (auto& w : rl::g_twin)
      same = same && std::ranges::any_of(rl::g_seen, [&](auto& s) { return s.shard == w.shard && s.static_db == w.static_db; });
    expect(same, "two modules asking for one role on a shard get the same object");

    t.bot().routes().command("put", [](context& c) -> task<> {
      co_await c.db<"cache", storage::memory_provider>().set("k", 5);
      auto v = co_await c.db("cache").get<int>("k");  // the same records through the config binding
      co_await c.reply(std::format("got {}", v.value_or(-1)));
    });
    t.user(1).send("/put");
    expect(t.replied("got 5"), "c.db<\"cache\", memory_provider>(): the role's records, a direct call");
    t.bot().routes().command("with", [](context& c) -> task<> {
      std::string kind;
      co_await c.with_db("cache", [&](auto& db) -> task<void> {
        kind = std::same_as<std::remove_cvref_t<decltype(db)>, storage::static_database<storage::memory_provider>> ? "memory" : "other";
        co_await db.set("w", 1);
      });
      auto w = co_await c.db("cache").get<int>("w");
      co_await c.reply(std::format("with {} {}", kind, w.value_or(-1)));
    });
    t.user(2).send("/with");
    expect(t.replied("with memory 1"), "with_db: the block runs once with the role's provider type");
  }
  auto unknown = start_error<^^rl_unknown>();
  expect(unknown.contains("lost") && unknown.contains("'nope'") && unknown.contains("configured"),
         "role<\"nope\">&: a start error naming the module: " + unknown);
  auto wrong = start_error<^^rl_wrong>();
  expect(wrong.contains("wrong") && wrong.contains("cache") && wrong.contains("redis_provider"),
         "role<\"cache\", redis_provider>& with a memory URL: a start error: " + wrong);
}

int main() {
  expect(true, "tasks 8-9: the rules and the scan are static_asserts");
  cbot::bot<^^fx> a(std::string("0:test"));  // builds; run() is not called
  expect(a.settings().token == "0:test", "bot<Roots...> keeps its config");
  injection();
  dispatch();
  texts();
  bench();
  roles();
  managers();
  everywhere_tests();
  return finish();
}
