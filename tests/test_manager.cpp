// Entity managers (plan 4d): entity checks and policy, the SIEVE cache, the per-shard manager.
import std;
import cbot.error;
import cbot.core;
import cbot.manager.entity;
import cbot.manager.sieve;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

// ---- entities ----
namespace ents {
struct [[=cbot::entity("users")]] user {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  int points = 0;
};
struct [[=cbot::entity("tuned"), =cbot::cache(5), =cbot::ttl(std::chrono::hours(1)), =cbot::write_behind(2s), =cbot::preload,
         =cbot::turn_timeout(10s)]] tuned {
  [[=cbot::key]] std::string id;
  [[=cbot::version]] std::uint64_t version = 0;
};
struct no_annotation {
  [[=cbot::key]] std::int64_t id = 0;
};
struct [[=cbot::entity("two")]] two_keys {
  [[=cbot::key]] std::int64_t a = 0;
  [[=cbot::key]] std::int64_t b = 0;
};
struct [[=cbot::entity("view")]] holds_view {
  [[=cbot::key]] std::int64_t id = 0;
  std::string_view name;
};
struct [[=cbot::entity("bad name")]] bad_name {
  [[=cbot::key]] std::int64_t id = 0;
};
}  // namespace ents

constexpr bool contains(std::string_view s, std::string_view part) { return s.find(part) != std::string_view::npos; }

static_assert(policy_of<ents::user>.name == "users" && policy_of<ents::user>.cache == 10'000 && !policy_of<ents::user>.versioned &&
              policy_of<ents::user>.write_behind.count() == 0 && policy_of<ents::user>.turn_timeout == 30s);
static_assert(policy_of<ents::tuned>.cache == 5 && policy_of<ents::tuned>.ttl == std::chrono::hours(1) &&
              policy_of<ents::tuned>.write_behind == 2s && policy_of<ents::tuned>.preload && policy_of<ents::tuned>.turn_timeout == 10s &&
              policy_of<ents::tuned>.versioned);
static_assert(std::same_as<entity_key_t<ents::user>, std::int64_t> && std::same_as<entity_key_t<ents::tuned>, std::string>);
static_assert(contains(entity_error<ents::no_annotation>(), "[[=cbot::entity(\"name\")]]"));
static_assert(contains(entity_error<ents::two_keys>(), "exactly one [[=cbot::key]]"));
static_assert(contains(entity_error<ents::holds_view>(), "shard_transferable"));
static_assert(contains(entity_error<ents::bad_name>(), "[A-Za-z0-9_]"));
static_assert(entity_type<ents::user> && !entity_type<ents::two_keys>);

void entity_tests() {
  expect(owner_shard(std::int64_t(7), 4) == shard_of(7, 4), "owner shard: an integer key");
  expect(owner_shard(std::pair<std::int64_t, std::int64_t>(-100, 5), 4) == shard_of(-100, 4), "owner shard: a pair, by its first integer");
  auto ann = owner_shard(std::string("ann"), 4);
  expect(ann == owner_shard(std::string("ann"), 4) && ann == shard_of(std::int64_t(fnv1a64("ann")), 4), "owner shard: a string, by FNV-1a");
  expect(owner_shard(std::int64_t(7), 1) == 0, "owner shard: one shard");
}

// ---- SIEVE (NSDI'24; reference: libCacheSim Sieve.c) ----
void sieve_tests() {
  detail::sieve_cache<std::string, int> c(3);
  std::vector<std::string> evicted;
  c.on_evict = [&](const std::string& k, int&) { evicted.push_back(k); };
  c.insert("a", 1);
  c.insert("b", 2);
  c.insert("c", 3);
  expect(c.find("a") && *c.find("a") == 1, "sieve: a hit");
  c.insert("d", 4);
  expect(evicted == std::vector<std::string>{"b"}, "sieve: the hand from the tail clears a (visited), evicts b");
  c.insert("e", 5);
  expect(evicted == std::vector<std::string>{"b", "c"} && c.size() == 3, "sieve: the hand goes on from where it stopped: c");
  c.pin("d");
  c.pin("e");
  c.insert("f", 6);
  expect(evicted.back() == "a" && c.find("d") && c.find("e"), "sieve: pinned d and e are passed over, a goes");
  c.pin("f");
  c.insert("g", 7);
  expect(c.size() == 4 && evicted.size() == 3, "sieve: every entry pinned: nothing evicted, the cache grows past its capacity");
  c.unpin("d");
  c.unpin("d");  // counted: one pin, an extra unpin does nothing
  c.insert("h", 8);
  expect(c.size() == 3 && std::ranges::contains(evicted, std::string("d")) && std::ranges::contains(evicted, std::string("g")),
         "sieve: back to its capacity once entries are unpinned");
  expect(c.find("e") && c.find("f") && c.find("h") && !c.find("d"), "sieve: the pinned ones stayed");
  c.insert("e", 50);
  expect(*c.find("e") == 50 && c.size() == 3, "sieve: insert of a present key replaces its value in place");
  expect(c.erase("e") && !c.erase("e") && c.size() == 2, "sieve: erase");
  c.unpin("f");
  for (int i = 0; i < 100; ++i) c.insert(std::format("k{}", i), i);
  expect(c.size() == 3, "sieve: stays at its capacity under churn");
}

int main() {
  entity_tests();
  sieve_tests();
  return finish();
}
