// Module texts: the words a module says, kept apart from its logic and checked at compile time.
export module examples.texts;
import std;
import cbot;

export namespace examples::texts {

struct [[=cbot::module("texts")]] greeter {
  // A field's default value is the English text. c.tr checks the arguments against it when the bot
  // is compiled: c.tr(&texts::greeting, 1) (one argument for two {}) does not build. A translation is
  // looked up by the key "texts.greeting" in the user's language; loading translations comes with
  // the library's Fluent support (phase 5b): today every user gets the English text.
  struct texts {
    std::string_view greeting = "Hello, {}! You have {} new messages.";
  };

  [[=cbot::on::command("greet", "Greet with a module text")]] std::string greet(cbot::context& c) {
    return c.tr(&texts::greeting, c.user().first_name, 3);
  }
};

}  // namespace examples::texts
