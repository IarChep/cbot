// Must not compile (plan 4e task 2): a service with a handler.
import std;
import cbot;
namespace s1 {
struct [[=cbot::service("s")]] s {
  [[=cbot::on::command("x")]] std::string x(cbot::context&) { return "x"; }
};
}  // namespace s1
static_assert(sizeof(cbot::app<^^s1>) > 0);
int main() {}
