// The showcase: every example in one bot, with a menu. It repeats none of their code: a bot on cbot
// is the modules the scan finds, so main.cpp scans the whole namespace `examples`. Two modules with
// the same command, button type or state would not compile together.
export module examples.showcase;
// One module of the project imports every bot module: what is imported here is what the scan sees.
export import examples.hello;
export import examples.dialogs;
export import examples.buttons;
export import examples.states;
export import examples.storage;
export import examples.jobs;
export import examples.services;
export import examples.guards;
export import examples.texts;
import std;
import cbot;

export namespace examples::showcase {

struct topic {  // a menu item
  [[=cbot::range(1, 9)]] std::uint8_t n;
};
struct back {};  // back to the menu

struct [[=cbot::module("showcase")]] showcase {
  [[=cbot::on::command("start", "The menu")]] cbot::task<> start(cbot::context& c);
  [[=cbot::on::button]] cbot::task<> open(cbot::context& c, topic t);
  [[=cbot::on::button]] cbot::task<> menu(cbot::context& c, back);
};

}  // namespace examples::showcase
