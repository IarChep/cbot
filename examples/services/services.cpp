module examples.services;
import std;
import cbot;

namespace examples::services {

cbot::task<> visits::run() {
  auto ticks = cbot::every(std::chrono::minutes(1));
  for (;;) {
    co_await ticks.next();
    ++minutes_up;  // runs on the service's own shard: no lock needed
  }
}

cbot::task<std::string> counter::visit(cbot::context&) {
  auto n = co_await v.call(&visits::visit);  // on shard 0, whichever shard this chat lives on
  co_return std::format("Visit #{}", n);
}

cbot::task<std::string> counter::stats(cbot::context&) { co_return co_await v.call(&visits::report); }

}  // namespace examples::services
