// Entities of managers (spec part F, plan 4d task 2): a struct marked [[=cbot::entity("users")]] with
// one [[=cbot::key]] field, stored as the collection of that name (storage spec 5.1). Its policy is
// read from annotations on the type (a string in a class template argument does not compile in
// GCC 16; the role and the table come from the config's "collections.<name>"):
//   struct [[=cbot::entity("users"), =cbot::cache(100'000), =cbot::write_behind(5s)]] user {
//     [[=cbot::key]] std::int64_t id;
//     std::string name;
//     [[=cbot::version]] std::uint64_t version = 0;   // optional: optimistic writes (F.2)
//   };
export module cbot.manager.entity;
import std;
import cbot.core;
import cbot.json;
export import cbot.storage;  // cbot::key, cbot::version on entity fields

export namespace cbot {

struct entity_t {
  const char* name;  // from std::define_static_string
};
consteval entity_t entity(std::string_view name) { return {std::define_static_string(name)}; }

// Entities kept in this shard's cache (SIEVE); 0 = no cache.
struct cache_t {
  std::size_t entries;
};
consteval cache_t cache(std::size_t entries) { return {entries}; }

// A cached entity is read again from storage after this long.
struct ttl_t {
  std::int64_t ms;
};
consteval ttl_t ttl(std::chrono::milliseconds d) { return {d.count()}; }

// update() returns once the cache has the change; the storage gets it within this interval (a crash
// loses up to that much). Without it: write-through.
struct write_behind_t {
  std::int64_t ms;
};
consteval write_behind_t write_behind(std::chrono::milliseconds d) { return {d.count()}; }

// Load the whole collection into the caches at start (small reference tables).
struct preload_t {};
inline constexpr preload_t preload{};

// The longest an asynchronous update() may hold its turn (default 30 s): then timeout_error, rolled back.
struct turn_timeout_t {
  std::int64_t ms;
};
consteval turn_timeout_t turn_timeout(std::chrono::milliseconds d) { return {d.count()}; }

struct entity_policy {
  std::string_view name;                      // the collection: table cbot_<name>, prefix <name>:
  std::size_t cache = 10'000;                 // entries per shard; 0 = no cache
  std::chrono::milliseconds ttl{0};           // 0 = cached until evicted
  std::chrono::milliseconds write_behind{0};  // 0 = write-through
  bool preload = false;
  std::chrono::milliseconds turn_timeout{30'000};
  bool versioned = false;                     // has a [[=cbot::version]] field
};

// 64-bit FNV-1a: the owner shard of a string key.
constexpr std::uint64_t fnv1a64(std::string_view s) noexcept {
  std::uint64_t h = 0xcbf29ce484222325ull;
  for (unsigned char c : s) h = (h ^ c) * 0x100000001b3ull;
  return h;
}

}  // namespace cbot

namespace cbot::entity_detail {

using std::meta::info;

template <class A>
consteval std::vector<info> annotations(info t) {
  return std::meta::annotations_of_with_type(t, ^^A);
}

consteval std::vector<info> fields(info t) {
  return std::meta::nonstatic_data_members_of(t, std::meta::access_context::unprivileged());
}

consteval std::vector<info> fields_with(info t, info annotation_type) {
  std::vector<info> out;
  for (auto m : fields(t))
    if (!std::meta::annotations_of_with_type(m, annotation_type).empty()) out.push_back(m);
  return out;
}

consteval std::string type_name(info t) { return std::string(std::meta::display_string_of(t)); }

consteval std::string text(std::string_view s) {
  std::string r;
  for (char c : s) r += c;
  return r;
}

consteval bool good_name(std::string_view n) {
  if (n.empty() || n.size() > 48) return false;
  for (char c : n)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
  return true;
}

template <class T>
consteval std::string error_of() {
  auto t = ^^T;
  auto pre = "entity " + type_name(t) + ": ";
  if (!std::is_class_v<T> || !std::is_aggregate_v<T>) return pre + "an entity is an aggregate struct";
  auto a = annotations<cbot::entity_t>(t);
  if (a.empty()) return pre + "mark it [[=cbot::entity(\"name\")]] (the name of its collection)";
  auto name = std::string_view(std::meta::extract<cbot::entity_t>(a[0]).name);
  if (!good_name(name)) return pre + "the name '" + text(name) + "' must be 1..48 characters of [A-Za-z0-9_]";
  auto keys = fields_with(t, ^^cbot::key_t);
  if (keys.size() != 1) return pre + "needs exactly one [[=cbot::key]] field";
  auto kt = std::meta::remove_cv(std::meta::type_of(keys[0]));
  if (!std::meta::is_integral_type(kt) && kt != std::meta::dealias(^^std::string))
    return pre + "the [[=cbot::key]] field must be an integer or std::string";
  auto versions = fields_with(t, ^^cbot::version_t);
  if (versions.size() > 1) return pre + "at most one [[=cbot::version]] field";
  if (versions.size() == 1 && !std::meta::is_integral_type(std::meta::remove_cv(std::meta::type_of(versions[0]))))
    return pre + "the [[=cbot::version]] field must be an integer";
  if (versions.size() == 1 && !annotations<cbot::write_behind_t>(t).empty())
    return pre + "write_behind and a [[=cbot::version]] field together: a conflict found at the flush could not run the update "
                 "again (drop one of them)";
  if (!shard_transferable<T>)
    return pre + "an entity crosses shards, so it must be shard_transferable (owning fields: no views, pointers or references)";
  if (!json::serializable<T>) return pre + "its fields must be JSON-serializable";
  return "";
}

}  // namespace cbot::entity_detail

export namespace cbot {

// Why T cannot be a manager's entity ("" = it can).
template <class T>
consteval std::string_view entity_error() {
  return std::define_static_string(entity_detail::error_of<T>());
}

template <class T>
concept entity_type = entity_error<T>().empty();

template <entity_type T>
inline constexpr entity_policy policy_of = [] {
  entity_policy p;
  auto t = ^^T;
  p.name = std::meta::extract<entity_t>(std::meta::annotations_of_with_type(t, ^^entity_t)[0]).name;
  if (auto a = std::meta::annotations_of_with_type(t, ^^cache_t); !a.empty()) p.cache = std::meta::extract<cache_t>(a[0]).entries;
  if (auto a = std::meta::annotations_of_with_type(t, ^^ttl_t); !a.empty())
    p.ttl = std::chrono::milliseconds(std::meta::extract<ttl_t>(a[0]).ms);
  if (auto a = std::meta::annotations_of_with_type(t, ^^write_behind_t); !a.empty())
    p.write_behind = std::chrono::milliseconds(std::meta::extract<write_behind_t>(a[0]).ms);
  p.preload = !std::meta::annotations_of_with_type(t, ^^preload_t).empty();
  if (auto a = std::meta::annotations_of_with_type(t, ^^turn_timeout_t); !a.empty())
    p.turn_timeout = std::chrono::milliseconds(std::meta::extract<turn_timeout_t>(a[0]).ms);
  p.versioned = !entity_detail::fields_with(t, ^^version_t).empty();
  return p;
}();

template <entity_type T>
using entity_key_t = std::remove_cv_t<typename[:std::meta::type_of(entity_detail::fields_with(^^T, ^^key_t)[0]):]>;

// The shard that owns an entity (plan 4d decision 10): an integer key by shard_of, a composite key
// by its first integer (as the memory store's partitions), a string key by its FNV-1a hash.
template <class K>
std::size_t owner_shard(const K& key, std::size_t shards) noexcept {
  if (shards <= 1) return 0;
  if constexpr (std::integral<K>)
    return shard_of(std::int64_t(key), shards);
  else if constexpr (requires { std::get<0>(key); })
    return owner_shard(std::get<0>(key), shards);
  else
    return shard_of(std::int64_t(fnv1a64(std::string_view(key))), shards);
}

}  // namespace cbot
