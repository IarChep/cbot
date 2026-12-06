// Dialogs: ask() lets a handler wait for the user's next message, so a conversation is plain code
// written top to bottom, not a state machine spread over several handlers.
export module examples.dialogs;
import std;
import cbot;

export namespace examples::dialogs {

struct [[=cbot::module("dialogs")]] dialogs {
  [[=cbot::on::command("signup", "Sign up: a short dialog")]] cbot::task<> signup(cbot::context& c);
};

}  // namespace examples::dialogs
