// task<T>: the out-of-line parts (frame allocation itself is inline in the interface).
module cbot.core.task;
import std;
import cbot.core.build_config;

namespace cbot {

long live_frames() noexcept {
  if constexpr (build::count_frames)
    return detail::live_frame_count.load(std::memory_order_relaxed);
  else
    return -1;
}

namespace detail {

std::coroutine_handle<> stopped_unwind(promise_base* p) noexcept {
  for (; p; p = p->parent)
    if (p->intercept) {
      if (p->stopped) return {};
      p->stopped = true;
      return p->continuation;
    }
  std::println(std::cerr, "cbot: a stopped coroutine has no interception point (scope, stopped_as_optional, loop.run)");
  std::terminate();
}

}  // namespace detail

}  // namespace cbot
