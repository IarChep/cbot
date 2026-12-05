// Must not compile (plan 4d task 9): manager::query checks its `?` count at compile time.
import std;
import cbot.core;
import cbot.manager;

struct [[=cbot::entity("qusers")]] quser {
  [[=cbot::key]] std::int64_t id = 0;
  int points = 0;
};

cbot::task<void> f(cbot::manager<quser>& m) { (void)co_await m.query("SELECT * FROM cbot_qusers WHERE points > ?"); }

int main() {}
