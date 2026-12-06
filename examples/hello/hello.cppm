// The smallest cbot bot: one module, two commands.
export module examples.hello;
import std;
import cbot;

export namespace examples::hello {

// A module is a class marked [[=cbot::module]]. Nothing registers it: cbot::bot<^^examples::hello>
// (main.cpp) scans the namespace at compile time and builds the dispatch tables from the annotations.
struct [[=cbot::module("hello")]] hello {
  // A command with a description: it is listed by /help and in Telegram's "/" menu.
  // A handler that returns a string has it sent as the reply.
  [[=cbot::on::command("hello", "Say hello")]] std::string hi(cbot::context& c) {
    return std::format("Hello, {}!", c.user().first_name);
  }

  // Command arguments are parsed into the parameters by their types: "/add 2 3" -> a = 2, b = 3.
  // "/add 2 x" never reaches the handler: the user gets the command's usage instead.
  [[=cbot::on::command("add", "Add two numbers: /add 2 3")]] std::string add(cbot::context&, int a, int b) {
    return std::format("{} + {} = {}", a, b, a + b);
  }
};

}  // namespace examples::hello
