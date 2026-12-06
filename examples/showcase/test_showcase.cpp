// The showcase without Telegram: every example's module in one bot, plus the menu.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.showcase;

using examples::showcase::topic;

int main() {
  cbot::set_button_secret("test-secret");  // the buttons example signs its Reset button
  cbot::testing::harness<^^examples> t;
  t.user(5).send("/start");
  expect(!t.last().empty() && cbot::testing::callback_data(t.last().at(0)).size() == 9, "the menu: one button per example");
  for (std::uint8_t n = 1; n <= 9; ++n) {
    t.user(5).press(topic{n});
    expect(t.replied("Try: /"), std::format("topic {} answers", n));
  }
  t.user(5).send("/hello");
  expect(t.replied("Hello, User5!"), "an example's command works inside the showcase");
  t.user(5).send("/add 2 3");
  expect(t.replied("2 + 3 = 5"), "and its arguments");
  t.user(5).send("/counter");
  expect(t.replied("Count: 0"), "buttons inside the showcase");
  t.user(5).send("/signup");
  t.user(5).press(topic{1});
  expect(t.replied("Try: /") && !t.replied("from 1 to 150") && !t.replied("try again"),
         "a menu press in the middle of a dialog opens the menu item; the dialog ends");
  for (auto cmd : {"/greet", "/stats", "/notes", "/remind 1 x", "/order"}) {
    t.user(6).send(cmd);
    expect(!t.silent(), std::format("{} answers inside the showcase", cmd));
  }
  t.user(7).send("/order");
  t.user(7).press(topic{2});
  expect(t.replied("Try: /") && !t.replied("S, M or L"), "a menu press while an order's state is set opens the menu item");
  t.user(7).send("/start");
  expect(t.replied("/cancel to stop"), "a command while an order's state is set: the state's rule answers, naming the way out");
  t.user(7).send("/cancel");
  t.user(7).send("/start");
  expect(t.replied("pick a feature"), "after /cancel the menu works again");
  return finish();
}
