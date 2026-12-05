// cbot::bot<^^roots> (phase 5 spec, part B; plan 5a task 2): the one entry point, and provide(obj)
// for the constructors of modules and services (a copy per shard).
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;

using namespace cbot;

namespace e2e {
struct cli {
  bool flag = false;
};
std::mutex g_mx;
std::set<const void*> g_seen;  // the addresses of the cli copies the modules got
struct [[=cbot::module("e2e")]] mod {
  const cli& args;
  explicit mod(const cli& a) : args(a) {
    std::lock_guard l(g_mx);
    g_seen.insert(&a);
  }
  [[=cbot::on::command("flag")]] std::string flag(context&) { return args.flag ? "flag on" : "flag off"; }
};
}  // namespace e2e

namespace e2e_missing {
struct need {
  int x = 0;
};
struct [[=cbot::module("needy")]] needy {
  explicit needy(const need&) {}
  [[=cbot::on::command("needy")]] std::string go(context&) { return "needy"; }
};
}  // namespace e2e_missing

int main() {
  cbot::config cfg;
  cfg.token = "0:test";
  cbot::bot<^^e2e> b(std::move(cfg));  // nothing runs yet, no network
  b.provide(e2e::cli{.flag = true});
  expect(b.settings().token == "0:test", "cbot::bot<^^roots> is made from a cbot::config");
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    e2e::g_seen.clear();
    {
      testing::harness<^^e2e> t({.threads = n}, e2e::cli{.flag = true});
      expect(t.user(1).send("/flag").size() > 0 && t.replied("flag on"), std::format("N={}: a module gets the provided object", n));
    }
    expect(e2e::g_seen.size() == n, std::format("N={}: every shard has its own copy ({} seen)", n, e2e::g_seen.size()));
  }
  std::string what;
  try {
    testing::harness<^^e2e_missing> t({.threads = 1});
  } catch (const config_error& e) {
    what = e.what();
  }
  expect(what.contains("module 'needy' needs") && what.contains("need"),
         "a type a constructor takes that nobody provided: an error at start naming the module and the type (" + what + ")");
  return finish();
}
