module examples.guards;
import std;
import cbot;

namespace examples::guards {

cbot::task<> guards::timing(cbot::context& c, cbot::next n) {
  auto t0 = std::chrono::steady_clock::now();
  co_await n();  // the handler (or the next middleware)
  auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0);
  cbot::log::info("/{} took {} us", c.command(), us.count());
}

cbot::task<> guards::failed(cbot::context& c, std::exception_ptr e) {
  co_await c.reply(std::format("Sorry, that failed: {}", cbot::describe(e)));
}

}  // namespace examples::guards
