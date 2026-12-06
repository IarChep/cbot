// Guards, middleware and error handlers: what runs around a module's handlers, and a module's config.
export module examples.guards;
import std;
import cbot;

export namespace examples::guards {

struct [[=cbot::module("guards")]] guards {
  // A module's own settings: config.json "modules": {"guards": {"owner": 123}}, or the environment
  // CBOT__MODULES__GUARDS__OWNER=123. Checked at start, like the library's config.
  struct config {
    std::int64_t owner = 0;
  };
  std::int64_t owner;
  explicit guards(const config& c) : owner(c.owner) {}

  bool is_owner(const cbot::context& c) const { return c.has_user() && c.user().id == owner; }

  // A guard is a condition of the rule: when it says no, the rule is skipped as if it did not match.
  [[=cbot::on::command("admin", "Owner only"), =cbot::guard<&guards::is_owner>{}]]
  std::string admin(cbot::context&) { return "Hello, owner."; }

  [[=cbot::on::command("boom", "Fail on purpose")]] std::string boom(cbot::context&) {
    throw std::runtime_error("boom");
  }

  // Middleware wraps this module's handlers (on::middleware(cbot::everywhere): every module's).
  [[=cbot::on::middleware]] cbot::task<> timing(cbot::context& c, cbot::next n);
  // This module's failures come here instead of the log and a generic "something went wrong".
  [[=cbot::on::error]] cbot::task<> failed(cbot::context& c, std::exception_ptr e);
};

}  // namespace examples::guards
