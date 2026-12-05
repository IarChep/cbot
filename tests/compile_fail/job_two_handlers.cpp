// Must not compile (plan 5a task 4): one job type with two on::job handlers.
import std;
import cbot;
namespace j2 {
struct tick {
  int n = 0;
};
struct [[=cbot::module("a")]] a {
  [[=cbot::on::job]] cbot::task<> f(cbot::job_context&, tick);
};
struct [[=cbot::module("b")]] b {
  [[=cbot::on::job]] cbot::task<> g(cbot::job_context&, tick);
};
}  // namespace j2
static_assert(sizeof(cbot::bot<^^j2>) > 0);
int main() {}
