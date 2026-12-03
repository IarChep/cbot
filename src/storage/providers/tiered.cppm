// tiered:<cache>+<persistent>[?ttl=300] (spec 8): a records provider over two roles. Reads go to the
// cache (a hit in memory answered without a frame), a miss to the persistent role, then into the
// cache for ttl seconds; writes go to the persistent role, then the cache entry is dropped. A write
// that bypasses this role (another process, the persistent role used directly) is seen after up to
// ttl. scan reads the persistent role. The config gives the two parts as URLs (cbot::storage_roles
// resolves role names); in a part `%`, `+` and `?` are written %25, %2B and %3F.
export module cbot.storage.providers.tiered;
import std;
import cbot.core;
import cbot.storage;
import cbot.storage.records;
import cbot.storage.roles;

export namespace cbot::storage {

namespace detail {
struct tiered_state;  // the two roles and the TTL (tiered.cpp)
}

class tiered_space {
 public:
  tiered_space(any_records* cache, any_records* persistent, std::chrono::milliseconds ttl) noexcept
      : cache_(cache), persistent_(persistent), ttl_(ttl) {}

  op<std::optional<record>> get(std::string key, record_opts o);
  op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o);
  op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o);
  op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl, record_opts o);
  op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts o);
  op<std::int64_t> add(std::string key, std::int64_t delta, record_opts o);
  op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts o);

 private:
  any_records* cache_;
  any_records* persistent_;
  std::chrono::milliseconds ttl_;
};

struct tiered_provider {
  // Checked when it opens: the persistent role must give versions and TTL.
  static constexpr capabilities caps{.ttl = true, .cas = true};
  using space = tiered_space;

  std::shared_ptr<detail::tiered_state> state;

  op<space> open_space(space_spec s);
  std::chrono::milliseconds ttl() const noexcept;
  static task<tiered_provider> open(const url& u);
};

// The warning logged when a tiered role opens (spec 7.5).
std::string tiered_notice(std::string_view cache, std::string_view persistent, std::chrono::milliseconds ttl);

}  // namespace cbot::storage
