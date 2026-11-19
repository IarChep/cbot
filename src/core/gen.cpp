module cbot.core.gen;
import std;

namespace cbot {

async_generator<std::size_t> every(std::chrono::milliseconds interval) {
  auto deadline = now();
  for (std::size_t n = 1;; ++n) {
    deadline += interval;
    co_await sleep(std::chrono::ceil<std::chrono::milliseconds>(deadline - now()));
    co_yield n;
  }
}

}  // namespace cbot
