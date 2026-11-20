// Frame allocation for task<T>: the one place that counts live frames (CBOT_COUNT_FRAMES is set on
// this file only, see lib/CMakeLists.txt).
module cbot.core.task;
import std;

namespace cbot {

namespace {
#ifdef CBOT_COUNT_FRAMES
std::atomic<long> g_live_frames{0};
#endif
}  // namespace

long live_frames() noexcept {
#ifdef CBOT_COUNT_FRAMES
  return g_live_frames.load(std::memory_order_relaxed);
#else
  return -1;
#endif
}

namespace detail {

void* frame_alloc(std::size_t n) {
  void* p = ::operator new(n);
#ifdef CBOT_COUNT_FRAMES
  g_live_frames.fetch_add(1, std::memory_order_relaxed);
#endif
  return p;
}

void frame_free(void* p, std::size_t n) noexcept {
#ifdef CBOT_COUNT_FRAMES
  g_live_frames.fetch_sub(1, std::memory_order_relaxed);
#endif
  ::operator delete(p, n);
}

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
