// Services: parts of a bot that are not handlers. A module gets one through its constructor; a
// service may run background work in run(). [[=cbot::single]] makes one instance for the whole bot
// (on shard 0) instead of one per shard: handlers on any shard reach it with remote<S>::call, a
// message to its shard, no locks.
export module examples.services;
import std;
import cbot;

export namespace examples::services {

struct [[=cbot::service("visits"), =cbot::single]] visits {
  std::int64_t count = 0;
  std::int64_t minutes_up = 0;
  std::int64_t visit() { return ++count; }
  std::string report() { return std::format("Visits: {}, up {} min", count, minutes_up); }
  cbot::task<> run();  // spawned after start(), cancelled when the bot stops
};

struct [[=cbot::module("services")]] counter {
  cbot::remote<visits>& v;  // a single service is reached through remote<S>, never as S&
  explicit counter(cbot::remote<visits>& r) : v(r) {}
  [[=cbot::on::command("visit", "Count a visit")]] cbot::task<std::string> visit(cbot::context& c);
  [[=cbot::on::command("stats", "Visits and uptime")]] cbot::task<std::string> stats(cbot::context& c);
};

}  // namespace examples::services
