// The texts example without Telegram.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.texts;

int main() {
  cbot::testing::harness<^^examples::texts> t;
  t.user(5).send("/greet");
  expect(t.replied("Hello, User5! You have 3 new messages."), "a module text with its arguments");
  return finish();
}
