// Must not compile (plan 4e task 2, decision 2): a service that takes a module.
import std;
import cbot;
namespace s2 {
struct [[=cbot::module("m")]] m {
  [[=cbot::on::command("m")]] std::string go(cbot::context&) { return "m"; }
};
struct [[=cbot::service("s")]] s {
  explicit s(m&) {}
};
}  // namespace s2
static_assert(sizeof(cbot::bot<^^s2>) > 0);
int main() {}
