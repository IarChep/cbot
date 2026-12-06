// The storage example without Telegram (memory storage; one shard, and four in the _n4 run).
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.storage;

int main() {
  cbot::testing::harness<^^examples::storage> t;
  t.user(5).send("/city");
  expect(t.replied("No city yet"), "nothing stored yet");
  t.user(5).send("/city Paris");
  t.user(5).send("/city");
  expect(t.replied("Your city: Paris"), "per-user data");
  t.user(6).send("/city");
  expect(t.replied("No city yet"), "another user has their own");
  t.user(5).send("/notes");
  expect(t.replied("No notes yet"), "no entity yet");
  t.user(5).send("/note tea");
  t.user(5).send("/note milk with honey");
  expect(t.replied("Saved (2 notes)"), "an entity updated through its manager; the last string takes the rest of the line");
  t.user(5).send("/notes");
  expect(t.replied("1. tea") && t.replied("2. milk with honey"), "get returns a copy");
  return finish();
}
