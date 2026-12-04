// Must not compile (plan 4d task 4): a manager's entity without its [[=cbot::key]] field.
import std;
import cbot.manager;

struct [[=cbot::entity("nokey")]] no_key {
  std::int64_t id = 0;
};

static_assert(sizeof(cbot::manager<no_key>) > 0);

int main() {}
