// Must not compile (plan 4e task 2, decision 1): run() with a std::stop_token.
import std;
import cbot;
namespace s4 {
struct [[=cbot::service("s")]] s {
  cbot::task<> run(std::stop_token);
};
}  // namespace s4
static_assert(sizeof(cbot::bot<^^s4>) > 0);
int main() {}
