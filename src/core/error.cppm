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

// What kind of storage failure (spec 4.6; Go database/sql's ErrBadConn rule, R2DBC's categories).
enum class storage_errc {
  unavailable,      // the operation was certainly not performed (the connection broke before sending): safe to retry
  unknown_outcome,  // the connection broke after sending: it may have been applied
  conflict,         // a version or a serialization conflict
  not_found,
  already_exists,
  constraint,       // an integrity constraint
  invalid,          // bad request: syntax, bad value, unsupported nesting
  timeout,
  unsupported,
  other,
};

struct storage_error : error {
  explicit storage_error(const std::string& msg, std::stacktrace t = std::stacktrace::current())
      : error(msg, std::move(t)) {}
  storage_error(storage_errc c, const std::string& msg, std::stacktrace t = std::stacktrace::current())
      : error(msg, std::move(t)), code_(c) {}
  inline storage_errc code() const noexcept { return code_; }

 private:
  storage_errc code_ = storage_errc::other;
};

}  // namespace cbot
