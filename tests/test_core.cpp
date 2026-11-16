import std;
import cbot.error;
import cbot.log;
import cbot.testing;

int main() {
  try {
    throw cbot::api_error("Bad Request", 400, std::nullopt);
  } catch (const cbot::error& e) {
    expect(std::string_view(e.what()) == "Bad Request", "message");
    expect(e.trace.size() > 0, "stacktrace captured");
  }
  expect_throws<cbot::net_error>(
      [] { throw cbot::net_error("x", std::make_error_code(std::errc::timed_out)); }, "net_error");

  try {
    throw cbot::api_error("Too Many Requests", 429, 5);
  } catch (const cbot::api_error& e) {
    expect(e.code == 429 && e.retry_after == 5, "api_error fields");
    cbot::log::exception(e);  // must not throw, prints trace
  }
  cbot::log::info("log works: {} {}", 1, "two");
  return finish();
}
