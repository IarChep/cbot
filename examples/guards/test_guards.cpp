// The guards example without Telegram; the module's config comes as config.json would give it.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.guards;

int main() {
  cbot::testing::harness<^^examples::guards> t({.modules_json = R"({"guards": {"owner": 7}})"});
  t.user(7).send("/admin");
  expect(t.replied("Hello, owner."), "the guard lets the owner in; owner from the module's config");
  t.user(8).send("/admin");
  expect(!t.replied("Hello, owner."), "the guard refuses anyone else");
  t.user(8).send("/boom");
  expect(t.replied("Sorry, that failed: boom"), "the module's on::error answers");
  return finish();
}
