module examples.buttons;
import std;
import cbot;

namespace examples::buttons {

namespace {
cbot::tg::keyboard keys(std::int16_t value) {
  return cbot::tg::keyboard{}
      .button("-1", step{-1, value})
      .button("+1", step{1, value})
      .row()
      .button("Reset", reset{value});
}
}  // namespace

cbot::task<> buttons::counter(cbot::context& c) { co_await c.reply("Count: 0", keys(0)); }

cbot::task<> buttons::pressed(cbot::context& c, step s) {
  auto value = static_cast<std::int16_t>(std::clamp(s.value + s.delta, -1000, 1000));
  co_await c.edit(std::format("Count: {}", value), keys(value));  // the message under the button
}

cbot::task<> buttons::reset_pressed(cbot::context& c, reset r) {
  co_await c.edit(std::format("Count: 0 (reset from {})", r.from), keys(0));
}

}  // namespace examples::buttons
