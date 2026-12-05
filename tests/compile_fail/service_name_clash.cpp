// Must not compile (plan 4e task 2, decision 3): a module and a service with one name.
import std;
import cbot;
namespace s5 {
struct [[=cbot::module("x")]] m {
  [[=cbot::on::command("m")]] std::string go(cbot::context&) { return "m"; }
};
struct [[=cbot::service("x")]] s {};
}  // namespace s5
static_assert(sizeof(cbot::bot<^^s5>) > 0);
int main() {}
