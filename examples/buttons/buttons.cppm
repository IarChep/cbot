// Buttons: the data behind an inline button is a struct. The library packs it into Telegram's 64
// bytes of callback_data and routes a press to the handler that takes that type.
export module examples.buttons;
import std;
import cbot;

export namespace examples::buttons {

// A press of -1 or +1. The counter itself travels in the button: no storage, and a button sent
// before a restart still works. [[=cbot::range]] bounds a field, so the value packs densely; change
// the struct and old buttons answer "out of date" instead of decoding into wrong values.
struct step {
  [[=cbot::range(-1, 1)]] std::int8_t delta;
  [[=cbot::range(-1000, 1000)]] std::int16_t value;
};

// A signed button carries an HMAC of its data (key: config button_secret): a client that edits the
// data gets nothing. Use it where the data grants something.
struct [[=cbot::signed_button{}]] reset {
  [[=cbot::range(-1000, 1000)]] std::int16_t from;
};

struct [[=cbot::module("buttons")]] buttons {
  [[=cbot::on::command("counter", "A counter in buttons")]] cbot::task<> counter(cbot::context& c);
  // One handler per button type: the type's id in the data picks it, with one lookup.
  [[=cbot::on::button]] cbot::task<> pressed(cbot::context& c, step s);
  [[=cbot::on::button]] cbot::task<> reset_pressed(cbot::context& c, reset r);
};

}  // namespace examples::buttons
