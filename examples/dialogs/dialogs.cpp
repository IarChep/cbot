// Coroutine bodies live here, not in the module interface (GCC 16).
module examples.dialogs;
import std;
import cbot;

namespace examples::dialogs {

cbot::task<> dialogs::signup(cbot::context& c) {
  // Each ask() sends the question and resumes with this user's next message, parsed as the type
  // asked for. A wrong answer (not a number, a failed check) gets the retry text and the question
  // stays open: the handler never sees it.
  auto name = co_await c.ask<std::string>("What is your name?", {.check = cbot::not_empty()});
  auto age = co_await c.ask<int>("How old are you?",
                                 {.check = cbot::between(1, 150), .retry = "A number from 1 to 150, please."});
  // choose(): one inline button per option; the index of the one pressed.
  auto plan = co_await c.choose("Pick a plan", {"Free", "Pro"});
  co_await c.reply(std::format("Welcome, {} ({}), plan {}.", name, age, plan == 0 ? "Free" : "Pro"));
  // /cancel, another command or a press on some other button throws cbot::dialog_cancelled into
  // this handler at the ask() it waits in: not an error, the handler just ends. A dialog lives in
  // memory and does not survive a restart of the bot: for that, see the states example.
}

}  // namespace examples::dialogs
