// The memory provider (spec 4.4, 8): records in a partition per shard, a hit on the calling shard
// answered without a coroutine frame; SQL in a temporary SQLite file shared by every shard and
// deleted with the store. Nothing survives a restart. The implementation lives in memory.cpp:
// GCC 16 cannot read back an interface holding these coroutines ("Bad file data").
export module cbot.storage.providers.memory;
import std;
import cbot.core;
import cbot.storage;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.providers.sqlite;
#endif

export namespace cbot::storage {

namespace detail {
struct memory_store;  // the partitions (memory.cpp)
}

// A record space of the memory store: keys are stored as (space number, key).
class memory_space {
 public:
  memory_space(detail::memory_store* s, std::uint32_t id) noexcept : s_(s), id_(id) {}

  op<std::optional<record>> get(std::string key, record_opts o);
  op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o);
  op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o);
  op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl, record_opts o);
  op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts o);
  op<std::int64_t> add(std::string key, std::int64_t delta, record_opts o);
  op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts o);

 private:
  detail::memory_store* s_;
  std::uint32_t id_;
};

// memory  — inside shards::run every shard's open() gets the same store (one partition per shard;
// a key lives in the partition of shard_of(hint), or of its hash without a hint); outside, every
// open() is a store of its own.
struct memory_provider {
  static constexpr capabilities caps{.ttl = true, .cas = true};
  using space = memory_space;
#ifdef CBOT_WITH_SQLITE
  static constexpr sql_dialect dialect = sqlite_provider::dialect;
  using connection = sqlite_connection;
  op<connection> connect();
#endif

  std::shared_ptr<detail::memory_store> store;

  op<space> open_space(space_spec s);
  std::filesystem::path sql_file() const;  // empty without SQLite
  static task<memory_provider> open(const url& u);
};

// The old kv_store over a memory store (until plan task 17).
std::unique_ptr<kv_store> make_memory_kv(std::size_t partitions = shard_count());
// Tests: operations each partition has served.
std::vector<std::size_t> memory_partition_ops(const kv_store& kv);

}  // namespace cbot::storage
