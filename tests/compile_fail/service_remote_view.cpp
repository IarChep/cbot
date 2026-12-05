// Must not compile (plan 4e task 4): remote<S>::call with a std::string_view argument (a view would
// cross shards: copy it into a std::string at the call).
import std;
import cbot;
struct [[=cbot::service("v"), =cbot::single]] v {
  std::size_t len(std::string_view s) { return s.size(); }
};
cbot::task<void> call() { (void)co_await cbot::remote<v>{}.call(&v::len, std::string_view("x")); }
int main() {}
