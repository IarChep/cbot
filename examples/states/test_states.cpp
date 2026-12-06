// The states example without Telegram, across a restart on a SQLite file.
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.states;

int main() {
  auto file = std::filesystem::temp_directory_path() / std::format("example-states-{}.db", std::random_device{}());
  auto url = "sqlite:" + file.string();
  {
    cbot::testing::harness<^^examples::states> t({.storage = url});
    t.user(5).send("/order");
    expect(t.replied("Which size"), "a state is set");
    t.user(5).send("XL");
    expect(t.replied("S, M or L, please."), "the state's rule validates");
    t.user(5).send("M");
    expect(t.replied("Where should we deliver"), "the next state, with data");
  }
  {
    cbot::testing::harness<^^examples::states> t({.storage = url});  // the bot restarted
    t.user(5).send("Baker Street 221b");
    expect(t.replied("Ordered: size M to Baker Street 221b."), "the state and its data survive a restart");
  }
  for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
  return finish();
}
