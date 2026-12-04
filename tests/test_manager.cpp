// Entity managers (plan 4d): entity checks and policy, the SIEVE cache, the per-shard manager.
import std;
import cbot.error;
import cbot.core;
import cbot.manager.entity;
import cbot.manager.sieve;
import cbot.manager;
import cbot.storage.collection;
import cbot.storage.roles;
import cbot.storage.database;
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
struct [[=cbot::entity("vusers")]] vuser {
  [[=cbot::key]] std::int64_t id = 0;
  std::string name;
  int points = 0;
  [[=cbot::version]] std::uint64_t version = 0;
};
struct [[=cbot::entity("fusers")]] fuser {
  [[=cbot::key]] std::int64_t id = 0;
  int points = 0;
};
}  // namespace ents

// The collection "fusers", replaced (storage spec 5.2): counts reads; a put that applies and then
// reports the connection lost (unknown_outcome) on demand.
struct failing_users {
  using key_type = std::int64_t;
  using value_type = ents::fuser;
  static inline std::map<std::int64_t, ents::fuser> data;
  static inline int reads = 0;
  static inline bool fail_put = false;
  explicit failing_users(storage::role_handle&) {}
  task<std::optional<ents::fuser>> get(const std::int64_t& k) {
    ++reads;
    auto it = data.find(k);
    co_return it == data.end() ? std::nullopt : std::optional(it->second);
  }
  task<std::uint64_t> put(const std::int64_t& k, const ents::fuser& v) {
    data[k] = v;
    if (fail_put) throw storage_error(storage_errc::unknown_outcome, "the connection was lost after sending");
    co_return 1;
  }
  task<bool> create(const std::int64_t& k, const ents::fuser& v) { co_return data.try_emplace(k, v).second; }
  task<bool> replace(const std::int64_t& k, const ents::fuser& v, std::uint64_t) {
    data[k] = v;
    co_return true;
  }
  task<bool> remove(const std::int64_t& k, std::optional<std::uint64_t>) { co_return data.erase(k) > 0; }
};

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

// ---- the manager of one shard (task 4) ----
task<void> local_suite(std::string url) {
  std::map<std::string, std::string> roles{{"default", url}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  auto& cols = st->cols();
  manager<ents::user> m(*st);
  expect(!(co_await m.get(1)), url + ": absent");
  expect(co_await m.insert(ents::user{1, "Ann", 0}), url + ": insert");
  ents::user bob{1, "Bob", 0};
  expect(!(co_await m.insert(bob)), url + ": insert of a present key -> false");
  auto a = co_await m.get(1);
  a->name = "changed";
  auto b = co_await m.get(1);
  expect(b && b->name == "Ann", url + ": get returns a copy");
  auto hit = m.get(1);
  expect(hit.await_ready(), url + ": a cache hit has no coroutine frame");
  (void)co_await std::move(hit);
  co_await m.update(1, [](ents::user& u) { u.points += 5; });
  auto* col = co_await cols.open<std::int64_t, ents::user>("users");
  auto after = co_await m.get(1);
  auto stored = co_await col->get(1);
  expect(after && after->points == 5 && stored && stored->points == 5, url + ": update writes through");
  bool threw = false;
  try {
    co_await m.update(1, [](ents::user& u) {
      u.points = 100;
      throw std::runtime_error("no");
    });
  } catch (const std::runtime_error&) {
    threw = true;
  }
  auto kept = co_await m.get(1);
  auto kept_stored = co_await col->get(1);
  expect(threw && kept->points == 5 && kept_stored->points == 5, url + ": the function threw: cache and storage unchanged");
  std::optional<storage_errc> missing;
  try {
    co_await m.update(99, [](ents::user& u) { ++u.points; });
  } catch (const storage_error& e) {
    missing = e.code();
  }
  expect(missing == storage_errc::not_found, url + ": update of an absent entity -> not_found");
  bool removed = co_await m.remove(1);
  bool again = co_await m.remove(1);
  auto gone = co_await m.get(1);
  expect(removed && !again && !gone, url + ": remove");

  // versioned: a write past the manager between get and update -> re-read, the function runs again
  manager<ents::vuser> vm(*st);
  auto* vcol = co_await cols.open<std::int64_t, ents::vuser>("vusers");
  (void)co_await vcol->put(1, ents::vuser{1, "V", 10, 0});
  (void)co_await vm.get(1);
  (void)co_await vcol->put(1, ents::vuser{1, "V", 50, 0});
  int calls = 0;
  co_await vm.update(1, [&calls](ents::vuser& u) {
    ++calls;
    u.points += 1;
  });
  auto v = co_await vm.get(1);
  auto vs = co_await vcol->get(1);
  expect(calls == 2 && v->points == 51 && vs->points == 51, std::format("{}: version conflict -> re-read, applied to the fresh value ({} calls)", url, calls));

  // unknown_outcome on the write: the error reaches the caller, the cached entry is dropped
  manager<ents::fuser> fm(*st);
  failing_users::data.clear();
  (void)co_await fm.insert(ents::fuser{7, 1});
  (void)co_await fm.get(7);
  failing_users::fail_put = true;
  std::optional<storage_errc> lost;
  try {
    co_await fm.update(7, [](ents::fuser& u) { ++u.points; });
  } catch (const storage_error& e) {
    lost = e.code();
  }
  failing_users::fail_put = false;
  auto reads = failing_users::reads;
  auto now = co_await fm.get(7);
  expect(lost == storage_errc::unknown_outcome && failing_users::reads == reads + 1 && now && now->points == 2,
         url + ": unknown_outcome -> the cache entry is dropped, the next get reads the storage");
}

int main() {
  entity_tests();
  sieve_tests();
  storage::register_collection_impl<failing_users>("fusers");
  {
    event_loop loop;
    loop.run(local_suite("memory"));
    loop.run(local_suite("sqlite::memory:"));
  }
  return finish();
}
