// Bot modules (spec part C): annotations, compile-time rules, scan, injection, dispatch tables.
import std;
import cbot.testing;
import cbot;
import cbot.test.modfix;
import cbot.testing.bot;

using namespace cbot;

// ---- task 10: injection, per-shard instances, start/stop, module config ----
namespace di {
std::vector<std::string> g_log;
struct counter {
  int n = 0;
};
struct [[=cbot::module("zeta")]] zeta {
  struct config {
    int size = 3;
  };
  const config& cfg;
  explicit zeta(const config& c) : cfg(c) { g_log.push_back("make zeta"); }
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
static_assert(contains(modules::rules_error<bad_config>(), "config"));
static_assert(contains(modules::rules_error<private_handler>(), "public"));
static_assert(contains(modules::rules_error<bad_middleware>(), "(context&, next)"));
static_assert(contains(modules::rules_error<bad_guard>(), "guard"));
static_assert(!modules::valid_module<bad_button> && modules::valid_module<good>);

// ---- task 9: scan ----

consteval std::string names(std::span<const std::meta::info> ms) {
  std::string out;
  for (auto m : ms) out += std::string(out.empty() ? "" : ",") + std::string(modules::module_name_of(m));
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
static_assert(std::derived_from<cbot::app<^^fx>, cbot::bot> && cbot::app<^^fx>::module_list.size() == 3);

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
}

}  // namespace

int main() {
  expect(true, "tasks 8-9: the rules and the scan are static_asserts");
  cbot::app<^^fx> a(std::string("0:test"));  // builds; run() is not called
  expect(a.settings().token == "0:test", "app<Roots...> is a bot");
  injection();
  return finish();
}
