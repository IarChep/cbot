// The hello example without Telegram: cbot::testing::harness runs the bot's modules on a fake Bot API.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.hello;


int main() {
  cbot::testing::harness<^^examples::hello> t;
  t.user(5).send("/hello");
  expect(t.replied("Hello, User5!"), "a command answered with a string");
  t.user(5).send("/add 2 3");
  expect(t.replied("2 + 3 = 5"), "arguments parsed into int, int");
  t.user(5).send("/add 2 x");
  expect(!t.replied(" = ") && t.replied("/add"), "a bad argument: the usage, not a crash");
  t.user(5).send("/help");
  expect(t.replied("Add two numbers"), "/help lists the commands with their descriptions");
  return finish();
}
