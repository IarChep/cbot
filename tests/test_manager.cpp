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
import cbot.storage;
import cbot.storage.providers.sqlite;
import cbot.bot.context;
import cbot.bot.router;
import cbot.testing.bot;
import cbot.testing.harness;
import cbot.modules;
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
  int v = 0;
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
struct [[=cbot::entity("slow"), =cbot::turn_timeout(std::chrono::milliseconds(50))]] slow {
  [[=cbot::key]] std::int64_t id = 0;
  int points = 0;
};
struct [[=cbot::entity("small"), =cbot::cache(3)]] small {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
};
struct [[=cbot::entity("nocache"), =cbot::cache(0)]] nocache {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
};
struct [[=cbot::entity("fresh"), =cbot::ttl(std::chrono::milliseconds(50))]] fresh {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
};
struct [[=cbot::entity("pre"), =cbot::preload]] pre {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
};
struct [[=cbot::entity("wb"), =cbot::write_behind(std::chrono::milliseconds(50)), =cbot::cache(1)]] wb {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
};
struct [[=cbot::entity("wbv"), =cbot::write_behind(std::chrono::milliseconds(50))]] wb_versioned {
  [[=cbot::key]] std::int64_t id = 0;
  [[=cbot::version]] std::uint64_t version = 0;
};
struct [[=cbot::entity("wbs"), =cbot::write_behind(std::chrono::hours(1))]] wb_scan {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
};
struct [[=cbot::entity("bat")]] bat {
  [[=cbot::key]] std::int64_t id = 0;
  int v = 0;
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
  static inline bool fail_get = false;
  static inline std::chrono::milliseconds delay{0};
  explicit failing_users(storage::role_handle&) {}
  task<std::optional<ents::fuser>> get(const std::int64_t& k) {
    ++reads;
    if (delay.count() > 0) co_await sleep(delay);
    if (fail_get) throw storage_error(storage_errc::unavailable, "the database is down");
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

// Char by char: under -fsanitize=undefined, string_view::find on a define_static_string pointer is not
// a constant expression (its null checks; see str() in modules/rules.cppm).
constexpr bool contains(std::string_view s, std::string_view part) {
  for (std::size_t i = 0; i + part.size() <= s.size(); ++i) {
    std::size_t j = 0;
    while (j < part.size() && s[i + j] == part[j]) ++j;
    if (j == part.size()) return true;
  }
  return false;
}

static_assert(policy_of<ents::user>.name == "users" && policy_of<ents::user>.cache == 10'000 && !policy_of<ents::user>.versioned &&
              policy_of<ents::user>.write_behind.count() == 0 && policy_of<ents::user>.turn_timeout == 30s);
static_assert(policy_of<ents::tuned>.cache == 5 && policy_of<ents::tuned>.ttl == std::chrono::hours(1) &&
              policy_of<ents::tuned>.write_behind == 2s && policy_of<ents::tuned>.preload && policy_of<ents::tuned>.turn_timeout == 10s &&
              !policy_of<ents::tuned>.versioned && policy_of<ents::vuser>.versioned);
static_assert(std::same_as<entity_key_t<ents::user>, std::int64_t> && std::same_as<entity_key_t<ents::tuned>, std::string>);
static_assert(contains(entity_error<ents::no_annotation>(), "[[=cbot::entity(\"name\")]]"));
static_assert(contains(entity_error<ents::two_keys>(), "exactly one [[=cbot::key]]"));
static_assert(contains(entity_error<ents::holds_view>(), "shard_transferable"));
static_assert(contains(entity_error<ents::bad_name>(), "[A-Za-z0-9_]"));
static_assert(entity_type<ents::user> && !entity_type<ents::two_keys>);
static_assert(contains(entity_error<ents::wb_versioned>(), "write_behind and a [[=cbot::version]] field"));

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

// ---- turns (task 5) ----
task<std::optional<ents::fuser>> get_fuser(manager<ents::fuser>& f, std::int64_t k) { co_return co_await f.get(k); }
task<int> get_fuser_failed(manager<ents::fuser>& f, std::int64_t k) {
  try {
    (void)co_await f.get(k);
  } catch (const storage_error&) {
    co_return 1;
  }
  co_return 0;
}

task<void> turns_suite() {
  std::map<std::string, std::string> roles{{"default", "memory"}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  manager<ents::user> m(*st);
  (void)co_await m.insert(ents::user{1, "A", 0});
  (void)co_await m.insert(ents::user{2, "B", 0});
  {  // an asynchronous update holds its turn; get does not wait and sees the last committed value
    std::optional<ents::user> during;
    co_await scope::run([&](scope& sc) -> task<void> {
      sc.spawn(m.update(1, [](ents::user& u) -> task<void> {
        co_await sleep(std::chrono::milliseconds(20));
        u.points = 7;
      }));
      co_await sleep(std::chrono::milliseconds(5));
      during = co_await m.get(1);
    });
    auto after = co_await m.get(1);
    expect(during && during->points == 0 && after->points == 7, "async update: get during the turn sees the committed value");
  }
  {  // one key: FIFO; two keys: in parallel
    std::vector<int> order;
    auto t0 = now();
    co_await scope::run([&](scope& sc) -> task<void> {  // arrivals in a known order (spawns may start in any order)
      sc.spawn(m.update(1, [&order](ents::user&) -> task<void> {
        co_await sleep(std::chrono::milliseconds(20));
        order.push_back(1);
      }));
      sc.spawn(m.update(2, [](ents::user&) -> task<void> { co_await sleep(std::chrono::milliseconds(20)); }));
      co_await sleep(std::chrono::milliseconds(2));
      sc.spawn(m.update(1, [&order](ents::user&) -> task<void> {
        order.push_back(2);
        co_return;
      }));
      co_await sleep(std::chrono::milliseconds(2));
      sc.spawn(m.update(1, [&order](ents::user&) -> task<void> {
        order.push_back(3);
        co_return;
      }));
    });
    auto took = now() - t0;
    expect(order == std::vector<int>{1, 2, 3}, "turns of one key: in the order they came");
    expect(took < std::chrono::milliseconds(39), std::format("turns of two keys run in parallel ({})", std::chrono::duration_cast<std::chrono::milliseconds>(took)));
  }
  {  // turn_timeout: rolled back, the next turn proceeds
    manager<ents::slow> sm(*st);
    (void)co_await sm.insert(ents::slow{1, 0});
    bool timed_out = false;
    try {
      co_await sm.update(1, [](ents::slow& x) -> task<void> {
        x.points = 9;
        co_await sleep(std::chrono::seconds(1));
      });
    } catch (const timeout_error&) {
      timed_out = true;
    }
    auto kept = co_await sm.get(1);
    co_await sm.update(1, [](ents::slow& x) { x.points = 3; });
    auto next = co_await sm.get(1);
    expect(timed_out && kept->points == 0 && next->points == 3, "turn_timeout: timeout_error, rolled back, the key's next turn runs");
  }
  {  // no update inside an update or a transaction; get inside is fine
    std::string inner, in_tx;
    std::optional<ents::user> seen;
    co_await m.update(1, [&](ents::user&) -> task<void> {
      seen = co_await m.get(2);
      try {
        co_await m.update(2, [](ents::user& u) { ++u.points; });
      } catch (const std::logic_error& e) {
        inner = e.what();
      }
    });
    co_await st->db().tx([&](storage::database&) -> task<void> {
      try {
        co_await m.update(2, [](ents::user& u) { ++u.points; });
      } catch (const std::logic_error& e) {
        in_tx = e.what();
      }
    });
    expect(seen && inner.contains("cannot start inside another update or a transaction") && in_tx.contains("cannot start inside"),
           "update inside update / db.tx: std::logic_error; get inside: fine");
  }
  {  // a stop during the function: rolled back, the turn freed
    auto before = co_await m.get(2);
    co_await scope::run([&](scope& sc) -> task<void> {
      sc.spawn(m.update(2, [](ents::user& u) -> task<void> {
        u.points = 1000;
        co_await sleep(std::chrono::hours(1));
      }));
      co_await sleep(std::chrono::milliseconds(5));
      sc.request_stop();
    });
    auto after = co_await m.get(2);
    auto* col = co_await st->cols().open<std::int64_t, ents::user>("users");
    auto stored = co_await col->get(2);
    co_await m.update(2, [](ents::user& u) { u.points = 4; });
    auto next = co_await m.get(2);
    expect(after->points == before->points && stored->points == before->points && next->points == 4,
           "a stopped update: nothing written, the turn freed");
  }
  {  // three changes past the manager in a row -> conflict; the cache holds the storage's value
    manager<ents::vuser> vm(*st);
    auto* vcol = co_await st->cols().open<std::int64_t, ents::vuser>("vusers");
    (void)co_await vcol->put(5, ents::vuser{5, "W", 0, 0});
    (void)co_await vm.get(5);
    int calls = 0;
    std::optional<storage_errc> code;
    try {
      co_await vm.update(5, [&](ents::vuser& u) -> task<void> {
        ++calls;
        (void)co_await vcol->put(5, ents::vuser{5, "W", 100 + calls, 0});
        u.points = -1;
      });
    } catch (const storage_error& e) {
      code = e.code();
    }
    auto cached = co_await vm.get(5);
    expect(code == storage_errc::conflict && calls == 3 && cached->points == 103, std::format("3 conflicts -> conflict ({} calls)", calls));
  }
  {  // single-flight: one read for 10 concurrent misses; a failed read reaches all, and is not kept
    manager<ents::fuser> fm(*st);
    failing_users::data.clear();
    failing_users::data[7] = ents::fuser{7, 70};
    failing_users::delay = std::chrono::milliseconds(10);
    auto reads = failing_users::reads;
    std::vector<task<std::optional<ents::fuser>>> gets;
    for (int i = 0; i < 10; ++i) gets.push_back(get_fuser(fm, 7));
    auto got = co_await when_all(std::move(gets));
    expect(failing_users::reads == reads + 1 && std::ranges::all_of(got, [](auto& g) { return g && g->points == 70; }),
           std::format("single-flight: {} read(s) for 10 misses", failing_users::reads - reads));
    failing_users::data[8] = ents::fuser{8, 80};
    failing_users::fail_get = true;
    reads = failing_users::reads;
    int failed = 0;
    std::vector<task<int>> tries;
    for (int i = 0; i < 10; ++i) tries.push_back(get_fuser_failed(fm, 8));
    auto results = co_await when_all(std::move(tries));
    for (int r : results) failed += r;
    failing_users::fail_get = false;
    failing_users::delay = {};
    auto again = co_await fm.get(8);
    expect(failed == 10 && failing_users::reads == reads + 2 && again && again->points == 80,
           "single-flight: a failed read reaches every waiter and is not kept");
  }
}

// The collection "wb", replaced: counts puts, fails them on demand.
struct counting_wb {
  using key_type = std::int64_t;
  using value_type = ents::wb;
  static inline std::map<std::int64_t, ents::wb> data;
  static inline int puts = 0;
  static inline bool fail_put = false;
  static inline std::chrono::milliseconds put_delay{0};  // a write that takes a while (a real suspension)
  explicit counting_wb(storage::role_handle&) {}
  task<std::optional<ents::wb>> get(const std::int64_t& k) {
    auto it = data.find(k);
    co_return it == data.end() ? std::nullopt : std::optional(it->second);
  }
  task<std::uint64_t> put(const std::int64_t& k, const ents::wb& v) {
    ++puts;
    if (put_delay.count() > 0) co_await sleep(put_delay);
    if (fail_put) throw storage_error(storage_errc::unavailable, "down");
    data[k] = v;
    co_return 1;
  }
  task<bool> create(const std::int64_t& k, const ents::wb& v) { co_return data.try_emplace(k, v).second; }
  task<bool> replace(const std::int64_t& k, const ents::wb& v, std::uint64_t) {
    data[k] = v;
    co_return true;
  }
  task<bool> remove(const std::int64_t& k, std::optional<std::uint64_t>) { co_return data.erase(k) > 0; }
};

// The bot's hard stop: the stop is intercepted and close() runs shielded (bot.cpp, serve()).
task<void> close_on_stop(manager<ents::wb>& m) {
  if (!co_await stopped_as_optional(sleep(std::chrono::hours(1)))) {
    co_await detail::unstoppable(m.close());
    co_await just_stopped();
  }
}

// ---- policies (task 8) ----
task<void> policy_suite(std::string sqlite_url) {
  std::map<std::string, std::string> roles{{"default", "memory"}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  auto& cols = st->cols();
  {  // cache(3): never more than 3; an entity with an open turn is not evicted
    manager<ents::small> m(*st);
    auto* col = co_await cols.open<std::int64_t, ents::small>("small");
    for (std::int64_t k = 1; k <= 20; ++k) (void)co_await col->put(k, ents::small{k, 0});
    for (std::int64_t k = 1; k <= 5; ++k) (void)co_await m.get(k);
    expect(m.cached() == 3, std::format("cache(3): {} cached", m.cached()));
    co_await scope::run([&](scope& sc) -> task<void> {
      sc.spawn(m.update(1, [](ents::small& x) -> task<void> {
        co_await sleep(std::chrono::milliseconds(30));
        x.v = 1;
      }));
      co_await sleep(std::chrono::milliseconds(5));
      for (std::int64_t k = 6; k <= 15; ++k) (void)co_await m.get(k);
    });
    auto hit = m.get(1);
    expect(hit.await_ready() && m.cached() <= 4, "cache(3): an entity in a turn is pinned, not evicted");
    (void)co_await std::move(hit);
  }
  {  // cache(0): nothing kept; update still works
    manager<ents::nocache> m(*st);
    (void)co_await m.insert(ents::nocache{1, 0});
    (void)co_await m.get(1);
    co_await m.update(1, [](ents::nocache& x) { x.v = 5; });
    auto got = co_await m.get(1);
    expect(m.cached() == 0 && got && got->v == 5, "cache(0): nothing cached, every get reads the storage");
  }
  {  // ttl: a write past the manager is seen after the ttl
    manager<ents::fresh> m(*st);
    auto* col = co_await cols.open<std::int64_t, ents::fresh>("fresh");
    (void)co_await col->put(1, ents::fresh{1, 1});
    (void)co_await m.get(1);
    (void)co_await col->put(1, ents::fresh{1, 2});
    auto before = co_await m.get(1);
    co_await sleep(std::chrono::milliseconds(60));
    auto after = co_await m.get(1);
    expect(before->v == 1 && after->v == 2, "ttl: cached until the ttl, read again after it");
  }
  {  // preload: the whole collection in the cache at open
    std::map<std::string, std::string> file_roles{{"default", sqlite_url}};
    auto fst = co_await storage::shard_storage::open(std::move(file_roles), {});
    auto* col = co_await fst->cols().open<std::int64_t, ents::pre>("pre");
    for (std::int64_t k = 1; k <= 10; ++k) (void)co_await col->put(k, ents::pre{k, int(k)});
    manager<ents::pre> m(*fst);
    co_await m.open();
    auto hit = m.get(7);
    expect(m.cached() == 10 && hit.await_ready(), std::format("preload: {} cached at open, a get is a hit", m.cached()));
    (void)co_await std::move(hit);
  }
  {  // write_behind: update returns before the write; one write per interval; a failed one is retried; close flushes
    manager<ents::wb> m(*st);
    counting_wb::data.clear();
    counting_wb::puts = 0;
    (void)co_await m.insert(ents::wb{1, 0});
    for (int i = 0; i < 3; ++i) co_await m.update(1, [](ents::wb& x) { ++x.v; });
    expect(counting_wb::data[1].v == 0 && counting_wb::puts == 0, "write_behind: update returns, the storage has the old value");
    co_await sleep(std::chrono::milliseconds(80));
    expect(counting_wb::data[1].v == 3 && counting_wb::puts == 1, std::format("write_behind: 3 updates, {} write(s) of the last value", counting_wb::puts));
    (void)co_await m.insert(ents::wb{2, 0});
    co_await m.update(2, [](ents::wb& x) { x.v = 7; });
    for (std::int64_t k = 3; k <= 6; ++k) counting_wb::data[k] = ents::wb{k, 0};
    for (std::int64_t k = 3; k <= 6; ++k) (void)co_await m.get(k);  // cache(1): a dirty entity is not evicted
    expect(m.cached() >= 2, std::format("write_behind: dirty entities stay cached under cache(1) ({} cached)", m.cached()));
    counting_wb::fail_put = true;
    co_await sleep(std::chrono::milliseconds(80));
    counting_wb::fail_put = false;
    expect(counting_wb::data[2].v == 0, "write_behind: a failed write leaves the entity dirty");
    co_await m.update(1, [](ents::wb& x) { x.v = 9; });
    co_await m.close();
    expect(counting_wb::data[2].v == 7 && counting_wb::data[1].v == 9, "write_behind: close() writes every dirty entity");
  }
  {  // a remove waits for the entity's write in flight: the entity does not come back
    manager<ents::wb> m(*st);
    counting_wb::data.clear();
    (void)co_await m.insert(ents::wb{4, 0});
    co_await m.update(4, [](ents::wb& x) { x.v = 1; });
    counting_wb::put_delay = std::chrono::milliseconds(40);
    co_await sleep(std::chrono::milliseconds(60));  // the flush (at 50 ms) is writing now
    bool removed = co_await m.remove(4);
    co_await sleep(std::chrono::milliseconds(40));
    counting_wb::put_delay = {};
    co_await m.close();
    expect(removed && !counting_wb::data.contains(4), "write_behind: a remove during the entity's write leaves no entity");
  }
  {  // a stopped shard: close() (shielded, as the bot runs it) still writes the dirty entity
    manager<ents::wb> m(*st);
    counting_wb::data.clear();
    (void)co_await m.insert(ents::wb{5, 0});
    co_await m.update(5, [](ents::wb& x) { x.v = 3; });
    counting_wb::put_delay = std::chrono::milliseconds(20);
    scope sc;
    sc.spawn(close_on_stop(m));
    co_await sleep(std::chrono::milliseconds(5));
    sc.request_stop();
    co_await sc.join();
    counting_wb::put_delay = {};
    expect(counting_wb::data[5].v == 3, "write_behind: close() during a stop writes the dirty entity");
  }
}

struct barrier_flag {
  std::atomic<int> n{0};
  task<void> arrive_and_wait(int all) {
    n.fetch_add(1);
    while (n.load() < all) co_await sleep(std::chrono::milliseconds(1));
  }
};

// ---- read: query and for_each read the storage (task 9) ----
task<void> read_suite(std::string sqlite_url) {
  std::map<std::string, std::string> roles{{"default", sqlite_url}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  {
    manager<ents::vuser> m(*st);
    for (std::int64_t k = 1; k <= 5; ++k) (void)co_await m.insert(ents::vuser{k, std::format("u{}", k), int(6 - k), 0});
    co_await m.update(1, [](ents::vuser& u) { u.points += 10; });
    auto top = co_await m.query("SELECT * FROM cbot_vusers WHERE points > ? ORDER BY points", 2);
    bool order = top.size() == 3 && top[0].id == 3 && top[1].id == 2 && top[2].id == 1 && top[2].points == 15 && top[0].name == "u3";
    expect(order, std::format("query: the rows asked for, in order ({} rows)", top.size()));
    expect(order && top[0].version > 0 && top[2].version > top[0].version, "query: the [[=cbot::version]] field is filled");
    std::size_t seen = 0;
    co_await m.for_each([&seen](const ents::vuser&) { ++seen; });
    std::size_t seen_async = 0;
    co_await m.for_each([&seen_async](const ents::vuser& u) -> task<void> {
      co_await yield();
      seen_async += u.id > 0;
    });
    expect(seen == 5 && seen_async == 5, std::format("for_each: every entity, sync and async ({}, {})", seen, seen_async));
  }
  {
    manager<ents::wb_scan> w(*st);
    (void)co_await w.insert(ents::wb_scan{1, 1});
    co_await w.update(1, [](ents::wb_scan& x) { x.v = 2; });
    int seen = -1;
    co_await w.for_each([&seen](const ents::wb_scan& x) { seen = x.v; });
    expect(seen == 1, "for_each reads the storage: a write_behind change not written yet is not seen");
    co_await w.close();
  }
  {
    std::map<std::string, std::string> mem_roles{{"default", "memory"}};
    auto mst = co_await storage::shard_storage::open(std::move(mem_roles), {});
    manager<ents::user> m(*mst);
    storage_errc code = storage_errc::other;
    try {
      (void)co_await m.query("SELECT * FROM cbot_users WHERE points > ?", 1);
    } catch (const storage_error& e) {
      code = e.code();
    }
    expect(code == storage_errc::unsupported, "query: a role whose entities are not SQL tables is unsupported");
  }
}

// for_each from every shard sees every shard's entities, each once.
void read_shard_tests(std::string sqlite_url) {
  constexpr int shards_n = 4, per_shard = 5;
  barrier_flag opened, inserted, done;
  std::atomic<int> bad{0};
  shards rt({.threads = shards_n});
  rt.run<void>([&](std::size_t i) -> task<void> {
    std::map<std::string, std::string> roles{{"default", sqlite_url}};
    auto st = co_await storage::shard_storage::open(std::move(roles), {});
    manager_set ms(*st);
    auto& m = ms.get<ents::user>();
    co_await opened.arrive_and_wait(shards_n);
    for (int j = 0; j < per_shard; ++j) {
      auto k = std::int64_t(1000 + int(i) * per_shard + j);
      if (!co_await m.insert(ents::user{k, "s", 0})) bad.fetch_add(1);
    }
    co_await inserted.arrive_and_wait(shards_n);
    std::map<std::int64_t, int> seen;
    co_await m.for_each([&seen](const ents::user& u) { ++seen[u.id]; });
    bool once = seen.size() == std::size_t(shards_n * per_shard) && std::ranges::all_of(seen, [](auto& kv) { return kv.second == 1; });
    if (!once) {
      bad.fetch_add(1);
      std::println(std::cerr, "shard {}: {} seen", i, seen.size());
    }
    co_await done.arrive_and_wait(shards_n);
    co_await ms.close();
  });
  expect(bad == 0, std::format("for_each from {} shards: every shard's entities, each once ({} bad)", shards_n, bad.load()));
}

// ---- batched loads (task 10) ----
// SQLite that counts the reads of table cbot_bat: single gets and batches (IN lists).
struct counting_sqlite {
  static constexpr storage::sql_dialect dialect = storage::sqlite_provider::dialect;
  static inline std::atomic<int> gets{0}, batches{0};
  struct connection {
    storage::sqlite_connection c;
    storage::op<storage::sql_result> exec(storage::statement_ref s, std::span<const storage::sql_value> params) {
      if (s.text.starts_with("SELECT") && s.text.contains("cbot_bat")) (s.text.contains(" IN (") ? batches : gets).fetch_add(1);
      return c.exec(s, params);
    }
    storage::op<void> reset() { return c.reset(); }
  };
  storage::sqlite_provider inner;
  storage::op<connection> connect() { return wrap(inner.connect()); }
  static task<connection> wrap(storage::op<storage::sqlite_connection> o) {
    connection x{co_await std::move(o)};
    co_return x;
  }
  static task<counting_sqlite> open(const storage::url& u) {
    counting_sqlite p;
    p.inner = co_await storage::sqlite_provider::open(u);
    co_return p;
  }
};

task<std::optional<ents::bat>> get_bat(manager<ents::bat>& m, std::int64_t k) { co_return co_await m.get(k); }
task<void> get_bat_failing(manager<ents::bat>& m, std::int64_t k, int& failed) {
  try {
    (void)co_await m.get(k);
  } catch (const storage_error&) {
    ++failed;
  }
}

task<void> batch_suite(std::string url) {
  std::map<std::string, std::string> roles{{"default", url}};
  auto st = co_await storage::shard_storage::open(std::move(roles), {});
  auto* col = co_await st->cols().open<std::int64_t, ents::bat>("bat");
  for (std::int64_t k = 1; k <= 32; ++k) (void)co_await col->put(k, ents::bat{k, int(k * 10)});
  manager<ents::bat> m(*st);
  co_await m.open();
  counting_sqlite::gets = 0;
  counting_sqlite::batches = 0;
  std::vector<task<std::optional<ents::bat>>> reads;
  for (std::int64_t k = 1; k <= 33; ++k) reads.push_back(get_bat(m, k));  // 33: absent
  auto got = co_await when_all(std::move(reads));
  bool each = got.size() == 33 && !got[32];
  for (std::size_t i = 0; i < 32 && each; ++i) each = got[i] && got[i]->id == std::int64_t(i + 1) && got[i]->v == int(i + 1) * 10;
  expect(each, "batched loads: 33 misses of one loop turn, each gets its own entity (or none)");
  expect(counting_sqlite::batches == 1 && counting_sqlite::gets == 0,
         std::format("batched loads: one statement for the turn ({} batch(es), {} single get(s))", counting_sqlite::batches.load(),
                     counting_sqlite::gets.load()));
  (void)co_await st->db().exec("DROP TABLE cbot_bat");
  int failed = 0;
  {
    scope sc(scope::errors::log);
    for (std::int64_t k = 40; k < 72; ++k) sc.spawn(get_bat_failing(m, k, failed));
    co_await sc.join();
  }
  expect(failed == 32, std::format("batched loads: a failed batch fails each of its 32 callers ({} failed)", failed));
  co_await m.close();
}

// ask() inside update (storage spec 7.2), through a bot
namespace ask_mod {
std::string g_what;
bool g_asked = false;
struct [[=cbot::module("rename")]] ren {
  [[=cbot::on::command("rename")]] task<> rename(context& c);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
};
task<> ren::rename(context& c) {
  auto& users = c.manager<ents::user>();
  (void)co_await users.insert(ents::user{1, "A", 0});
  co_await users.update(1, [&c](ents::user& u) -> task<void> {
    g_asked = true;
    u.name = co_await c.ask("New name?");
  });
}
task<> ren::failed(context&, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::logic_error& x) {
    g_what = x.what();
  } catch (...) {
  }
  co_return;
}
}  // namespace ask_mod

void ask_inside_update() {
  testing::harness<^^ask_mod> t({.threads = 1});
  auto& out = t.user(1).send("/rename");
  expect(ask_mod::g_what.contains("manager's update") && std::ranges::none_of(out, [](auto& s) { return s.json.contains("New name?"); }),
         "ask() inside update: std::logic_error, nothing asked: " + ask_mod::g_what);
}

// ---- the per-shard set, c.manager<T>() (task 6) ----
namespace pts_mod {
struct [[=cbot::module("pts")]] pts {
  [[=cbot::on::command("pts")]] task<> go(context& c);
};
task<> pts::go(context& c) {
  auto& users = c.manager<ents::user>();
  ents::user fresh{c.user().id, "u", 0};
  (void)co_await users.insert(fresh);
  co_await users.update(c.user().id, [](ents::user& u) { ++u.points; });
  auto u = co_await users.get(c.user().id);
  co_await c.reply(std::format("points {}", u->points));
}
}  // namespace pts_mod

void wiring_tests() {
  testing::harness<^^pts_mod> t;  // CBOT_TEST_THREADS shards (the _n4 twin: 4)
  bool all = true;
  for (std::int64_t id = 1; id <= 8; ++id) {
    t.user(id).send("/pts");
    auto& out = t.user(id).send("/pts");
    all = all && !out.empty() && out.back().json.contains("points 2");
  }
  expect(all, std::format("c.manager<T>() in handlers, {} shard(s): each user's own entity", t.bot().threads()));
}

// ---- owner shards (task 7): 4 real shards over one memory store ----

task<void> bump_many(manager<ents::user>& m, int times, std::atomic<int>& thrown, std::atomic<int>& calls) {
  for (int i = 0; i < times; ++i) {
    // a memory role answers at once: without a real suspension the chain of awaits grows the stack
    // under ASan/TSan (no tail calls there); a yield now and then unwinds it
    if (i % 100 == 99) co_await yield();
    try {
      co_await m.update(1, [&calls](ents::user& u) {
        if (calls.fetch_add(1) % 100 == 99) throw std::runtime_error("every 100th");
        ++u.points;
      });
    } catch (const std::runtime_error&) {
      thrown.fetch_add(1);
    }
  }
}

void shard_tests() {
  constexpr int shards_n = 4, per_shard = 2500;
  barrier_flag opened, inserted, bumped, counted, checked;
  std::atomic<int> thrown{0}, calls{0}, wrong{0}, remote_cached{0}, ran_on_caller{0};
  std::atomic<std::int64_t> total{-1}, stored{-1};
  shards rt({.threads = shards_n});
  rt.run<void>([&](std::size_t i) -> task<void> {
    std::map<std::string, std::string> roles{{"default", "memory"}};
    auto st = co_await storage::shard_storage::open(std::move(roles), {});
    manager_set ms(*st);
    auto& m = ms.get<ents::user>();
    co_await opened.arrive_and_wait(shards_n);
    auto me = std::int64_t(100 + i);  // keys owned by various shards
    if (!co_await m.insert(ents::user{me, "x", 0})) wrong.fetch_add(1);
    if (i == 0) (void)co_await m.insert(ents::user{1, "hot", 0});
    co_await inserted.arrive_and_wait(shards_n);
    for (std::int64_t k = 100; k < 100 + shards_n; ++k) {
      auto u = co_await m.get(k);
      if (!u || u->id != k) wrong.fetch_add(1);
    }
    std::size_t local_frame = shard_id();
    std::size_t seen = 99;
    co_await m.update(100 + std::int64_t((i + 1) % shards_n), [&seen](ents::user& u) {  // a key some other shard may own
      seen = shard_id();
      ++u.points;
    });
    if (seen == local_frame) ran_on_caller.fetch_add(1);
    co_await bump_many(m, per_shard, thrown, calls);
    co_await bumped.arrive_and_wait(shards_n);
    std::size_t owned = 0;  // a shard caches only the keys it owns
    for (std::int64_t k : {std::int64_t(1), std::int64_t(100), std::int64_t(101), std::int64_t(102), std::int64_t(103)})
      owned += owner_shard(k, shards_n) == shard_id();
    if (m.cached() != owned) remote_cached.fetch_add(1);
    if (owner_shard(std::int64_t(1), shards_n) == shard_id()) {
      auto u = co_await m.get(1);
      total.store(u ? u->points : -1);
      auto* col = co_await st->cols().open<std::int64_t, ents::user>("users");
      auto s = co_await col->get(1);
      stored.store(s ? s->points : -1);
    }
    co_await counted.arrive_and_wait(shards_n);  // no remove reaches an owner still counting its cache
    bool removed = co_await m.remove(me);
    if (!removed) wrong.fetch_add(1);
    co_await checked.arrive_and_wait(shards_n);
    co_await ms.close();
  });
  expect(wrong == 0, std::format("cross-shard insert, get and remove act as local ones ({} wrong)", wrong.load()));
  expect(remote_cached == 0, "a shard caches only the entities it owns");
  expect(ran_on_caller == shards_n, "an update's function runs on the caller's shard (it may capture the caller's locals)");
  auto expected = std::int64_t(shards_n * per_shard - thrown.load());
  expect(total == expected && stored == expected,
         std::format("{} concurrent updates of one key from {} shards: exact ({} cached, {} stored, {} expected, {} threw)",
                     shards_n * per_shard, shards_n, total.load(), stored.load(), expected, thrown.load()));
}

// A remote update stopped during its function gives the owner's turn back at once (a message), not
// after the turn_timeout (30 s for ents::user).
void lease_tests() {
  std::atomic<bool> done{false};
  std::atomic<long> waited_ms{-1};
  std::atomic<int> points{-1};
  shards rt({.threads = 2});
  rt.run<void>([&](std::size_t i) -> task<void> {
    std::map<std::string, std::string> roles{{"default", "memory"}};
    auto st = co_await storage::shard_storage::open(std::move(roles), {});
    manager_set ms(*st);
    auto& m = ms.get<ents::user>();
    if (i == 0) {
      std::int64_t k = 1;
      while (owner_shard(k, 2) != 1) ++k;  // a key shard 1 owns
      (void)co_await m.insert(ents::user{k, "far", 0});
      co_await scope::run([&](scope& sc) -> task<void> {
        sc.spawn(m.update(k, [](ents::user& u) -> task<void> {
          u.points = 1000;
          co_await sleep(std::chrono::hours(1));
        }));
        co_await sleep(std::chrono::milliseconds(20));
        sc.request_stop();
      });
      auto t0 = now();
      co_await m.update(k, [](ents::user& u) { ++u.points; });
      waited_ms.store(long(std::chrono::duration_cast<std::chrono::milliseconds>(now() - t0).count()));
      auto u = co_await m.get(k);
      points.store(u ? u->points : -1);
      done.store(true);
    } else {
      while (!done.load()) co_await sleep(std::chrono::milliseconds(1));
    }
    co_await ms.close();
  });
  expect(waited_ms >= 0 && waited_ms < 1000 && points == 1,
         std::format("a stopped remote update gives its lease back at once ({} ms, points {})", waited_ms.load(), points.load()));
}

int main() {
  entity_tests();
  sieve_tests();
  storage::register_collection_impl<failing_users>("fusers");
  storage::register_collection_impl<counting_wb>("wb");
  storage::register_provider<counting_sqlite>("csqlite");
  {
    event_loop loop;
    loop.run(local_suite("memory"));
    loop.run(local_suite("sqlite::memory:"));
    loop.run(turns_suite());
    auto file = std::filesystem::temp_directory_path() / std::format("cbot-pre-{}.db", std::random_device{}());
    loop.run(policy_suite("sqlite:" + file.string()));
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
    auto bfile = std::filesystem::temp_directory_path() / std::format("cbot-batch-{}.db", std::random_device{}());
    loop.run(batch_suite("csqlite:" + bfile.string()));
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(bfile.string() + ext);
    auto rfile = std::filesystem::temp_directory_path() / std::format("cbot-read-{}.db", std::random_device{}());
    loop.run(read_suite("sqlite:" + rfile.string()));
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(rfile.string() + ext);
  }
  {
    auto sfile = std::filesystem::temp_directory_path() / std::format("cbot-read-n4-{}.db", std::random_device{}());
    read_shard_tests("sqlite:" + sfile.string());
    for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(sfile.string() + ext);
  }
  ask_inside_update();
  wiring_tests();
  shard_tests();
  lease_tests();
  return finish();
}
