// Must not compile (plan 4e task 2): services that take each other.
import std;
import cbot;
namespace s3 {
struct b;
struct [[=cbot::service("a")]] a {
  explicit a(b&) {}
};
struct [[=cbot::service("b")]] b {
  explicit b(a&) {}
};
}  // namespace s3
static_assert(sizeof(cbot::app<^^s3>) > 0);
int main() {}
