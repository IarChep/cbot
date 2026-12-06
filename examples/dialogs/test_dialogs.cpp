// The dialogs example without Telegram.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.dialogs;

int main() {
  cbot::testing::harness<^^examples::dialogs> t;
  t.user(5).send("/signup");
  expect(t.replied("What is your name?"), "ask sends the question");
  t.user(5).send("Ann");
  expect(t.replied("How old are you?"), "the answer goes back into the handler");
  t.user(5).send("abc");
  expect(t.replied("A number from 1 to 150"), "not a number: the retry text");
  t.user(5).send("200");
  expect(t.replied("A number from 1 to 150"), "out of range: the retry text");
  t.user(5).send("30");
  expect(t.replied("Pick a plan"), "choose shows buttons");
  t.user(5).press("Pro");
  expect(t.replied("Welcome, Ann (30), plan Pro."), "the dialog reads top to bottom");
  t.user(5).send("/signup");
  t.user(5).send("/cancel");
  expect(t.replied("Cancelled."), "/cancel ends a dialog");
  return finish();
}
