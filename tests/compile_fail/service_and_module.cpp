// Must not compile (plan 4e task 2): one class marked both a module and a service.
import std;
import cbot;
namespace s6 {
struct [[=cbot::module("m"), =cbot::service("s")]] both {
  [[=cbot::on::command("m")]] std::string go(cbot::context&) { return "m"; }
};
}  // namespace s6
static_assert(sizeof(cbot::app<^^s6>) > 0);
int main() {}
