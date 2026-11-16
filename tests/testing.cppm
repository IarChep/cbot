export module cbot.testing;
import std;

// module linkage (not internal) so exported templates may use them
int g_checks = 0;
int g_failures = 0;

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

export int finish() {
  std::println(std::cerr, "{} checks, {} failed", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
