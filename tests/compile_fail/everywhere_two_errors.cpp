// Must not compile (plan 5a task 3): two modules with on::error(cbot::everywhere).
import std;
import cbot;
namespace e2 {
struct [[=cbot::module("a")]] a {
  [[=cbot::on::error(cbot::everywhere)]] cbot::task<> f(cbot::context&, std::exception_ptr);
};
struct [[=cbot::module("b")]] b {
  [[=cbot::on::error(cbot::everywhere)]] cbot::task<> f(cbot::context&, std::exception_ptr);
};
}  // namespace e2
static_assert(sizeof(cbot::bot<^^e2>) > 0);
int main() {}
