// The buttons example without Telegram.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.buttons;

using examples::buttons::reset;
using examples::buttons::step;

int main() {
  cbot::set_button_secret("test-secret");  // signed buttons need one (main.cpp sets it from the config)
  {
    cbot::testing::harness<^^examples::buttons> t;
    t.user(5).send("/counter");
    expect(t.replied("Count: 0"), "a keyboard of typed buttons");
    t.user(5).press(step{1, 0});
    expect(t.replied("Count: 1"), "the press decodes into the struct; the message is edited");
    t.user(5).press(step{1, 1});
    expect(t.replied("Count: 2"), "the value travels in the button");
    t.user(5).press(reset{2});
    expect(t.replied("Count: 0 (reset from 2)"), "a signed button");
    auto forged = cbot::encode_button(reset{2});
    forged.back() = forged.back() == 'A' ? 'B' : 'A';  // the data changed on the way: its signature no longer fits
    auto out = t.bot().press(forged, 5, 5);
    expect(std::ranges::none_of(out, [](auto& s) { return s.json.contains("reset from"); }), "a forged signed button is refused");
  }
  cbot::testing::harness<^^examples::buttons> again;  // a restarted bot
  again.user(5).press(step{-1, 7});
  expect(again.replied("Count: 6"), "an old button still works after a restart: no storage");
  return finish();
}
