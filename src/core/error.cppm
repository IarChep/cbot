export module cbot.error;
import std;

export namespace cbot {

// Base of every cbot exception; the stack is captured where the exception is constructed.
struct error : std::runtime_error {
  std::stacktrace trace;
  explicit error(const std::string& msg, std::stacktrace t = std::stacktrace::current())
      : std::runtime_error(msg), trace(std::move(t)) {}
};

struct net_error : error {
  std::error_code code;
  net_error(const std::string& msg, std::error_code c,
            std::stacktrace t = std::stacktrace::current())
      : error(std::format("{}: {}", msg, c.message()), std::move(t)), code(c) {}
};

struct tls_error : error {
  using error::error;
};

struct http_error : error {
  using error::error;
};

struct api_error : error {
  int code;
  std::optional<int> retry_after;
  api_error(const std::string& msg, int c, std::optional<int> retry,
            std::stacktrace t = std::stacktrace::current())
      : error(msg, std::move(t)), code(c), retry_after(retry) {}
};

struct config_error : error {
  using error::error;
};

struct storage_error : error {
  using error::error;
};

}  // namespace cbot
