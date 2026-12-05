// Must not compile (plan 4e task 4): a module that takes a [[=cbot::single]] service by S&.
import std;
import cbot;
namespace s7 {
struct [[=cbot::service("v"), =cbot::single]] v {};
struct [[=cbot::module("m")]] m {
  explicit m(v&) {}
  [[=cbot::on::command("m")]] std::string go(cbot::context&) { return "m"; }
};
}  // namespace s7
void make(cbot::modules::shard_env env) { cbot::modules::shard_set<^^s7> set(std::move(env)); }
int main() {}
