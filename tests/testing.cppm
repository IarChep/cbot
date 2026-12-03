export module cbot.testing;
import std;
import cbot.core.task;
import cbot.core.loop;

// module linkage (not internal) so exported templates may use them; atomic: shards check in parallel
std::atomic<int> g_checks = 0;
std::atomic<int> g_failures = 0;

export void expect(bool ok, std::string_view what = {},
                   std::source_location loc = std::source_location::current()) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::println(std::cerr, "FAIL {}:{}: {}", loc.file_name(), loc.line(), what);
  }
}

export template <class E, class F>
void expect_throws(F&& f, std::string_view what = {},
                   std::source_location loc = std::source_location::current()) {
  try {
    std::forward<F>(f)();
  } catch (const E&) {
    expect(true, what, loc);
    return;
  } catch (const std::exception& e) {
    expect(false, std::format("{}: wrong exception: {}", what, e.what()), loc);
    return;
  } catch (...) {
    expect(false, std::format("{}: wrong exception type", what), loc);
    return;
  }
  expect(false, std::format("{}: no exception thrown", what), loc);
}

// Spec H.2: no coroutine outlives its owner. Checked when the process ends, after main's loops,
// scopes and stores are gone (finish() runs while they still exist): a frame left then is a leak.
struct frame_check {
  ~frame_check() {
    if (auto n = cbot::live_frames(); n > 0) {
      std::println(std::cerr, "FAIL: {} coroutine frame(s) still alive when the test ended", n);
      std::_Exit(1);
    }
  }
};
frame_check g_frame_check;

// Runs `t`; if it is stopped, records that in `seen` and passes the stop on (tests of "this wait was
// cancelled": a stop is not an exception, so there is nothing to catch).
export template <class T>
cbot::task<T> stop_seen(cbot::task<T> t, bool& seen) {
  auto r = co_await cbot::stopped_as_optional(std::move(t));
  if (!r) {
    seen = true;
    co_await cbot::just_stopped();
  }
  if constexpr (!std::is_void_v<T>) co_return std::move(*r);
}

export template <cbot::awaitable A>
auto stop_seen(A a, bool& seen) {
  return stop_seen(cbot::detail::as_task(std::move(a)), seen);
}

export int finish() {
  std::println(std::cerr, "{} checks, {} failed", g_checks.load(), g_failures.load());
  return g_failures.load() == 0 ? 0 : 1;
}
