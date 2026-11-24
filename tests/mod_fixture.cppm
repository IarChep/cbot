// Bot modules in an imported C++ module, for test_modules: the namespace scan must find them here.
export module cbot.test.modfix;
import std;
import cbot;

export namespace fx {

struct [[=cbot::module("notes")]] notes {
  [[=cbot::on::command("note", "Take a note")]] std::string note(cbot::context&) { return "noted"; }
};

struct [[=cbot::module("aaa_first"), =cbot::priority(5)]] early {
  [[=cbot::on::text]] std::string any(cbot::context&) { return "early"; }
};

struct [[=cbot::module("debug"), =cbot::disabled]] debug_tools {};

struct plain_helper {};  // not a module

namespace admin {
struct [[=cbot::module("admin")]] panel {
  [[=cbot::on::command("ban")]] std::string ban(cbot::context&, std::int64_t who) { return std::format("banned {}", who); }
};
}  // namespace admin

}  // namespace fx

export namespace fx2 {
struct [[=cbot::module("notes")]] dup {};  // the same name as fx::notes
}  // namespace fx2
