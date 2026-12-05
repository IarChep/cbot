// Services (spec G.1, plan 4e): annotations, scan and compile-time rules (task 2), per-shard
// instances and their lifecycle (task 3), single services and remote<S> (task 4).
import std;
import cbot.testing;
import cbot;

using namespace cbot;

// ---- task 2: scan and rules ----
namespace far {  // outside the roots: pulled in because a module takes it
struct [[=cbot::service("archive")]] archive {};
}  // namespace far
namespace svc {
struct [[=cbot::service("clock")]] clock {
  cbot::task<> run();
};
struct [[=cbot::service("mailer")]] mailer {
  clock& c;
  explicit mailer(clock& cc) : c(cc) {}
};
struct [[=cbot::module("news")]] news {
  news(mailer&, far::archive&) {}
  [[=cbot::on::command("news")]] std::string go(context&) { return "news"; }
};
cbot::task<> clock::run() { co_return; }
}  // namespace svc

consteval bool names_are(std::span<const std::meta::info> found, std::initializer_list<std::string_view> want) {
  if (found.size() != want.size()) return false;
  std::size_t i = 0;
  for (auto w : want)
    if (modules::service_name_of(found[i++]) != w) return false;
  return true;
}
static_assert(modules::services_error<^^svc>().empty(), modules::services_error<^^svc>());
static_assert(names_are(modules::scan_services<^^svc>(), {"archive", "clock", "mailer"}),
              "services: by name, dependencies first, one taken by a module pulled in from outside the roots");
static_assert(modules::service_error<svc::clock>().empty() && !modules::is_single_service(^^svc::clock));
static_assert(modules::service_error<svc::news>().contains("is not a service"));

int main() {
  expect(true, "task 2: the scan and the rules are static_asserts and compile_fail tests");
  return finish();
}
