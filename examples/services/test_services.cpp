// The services example without Telegram.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.services;

int main() {
  {
    cbot::testing::harness<^^examples::services> t;  // one shard, and four in the _n4 run
    for (std::int64_t u = 1; u <= 20; ++u) t.user(u).send("/visit");  // users land on different shards
    t.user(1).send("/stats");
    expect(t.replied("Visits: 20"), "one shared counter, exact from every shard");
  }
  {
    cbot::testing::harness<^^examples::services> t({.threads = 1, .virtual_time = true});
    t.advance(std::chrono::minutes(3));
    t.user(1).send("/stats");
    expect(t.replied("up 3 min"), "run() ticks in the background");
  }
  return finish();
}
