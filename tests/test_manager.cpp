// Entity managers (plan 4d): entity checks and policy, the SIEVE cache, the per-shard manager.
import std;
import cbot.error;
import cbot.core;
import cbot.manager.entity;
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

int main() {
  entity_tests();
  return finish();
}
