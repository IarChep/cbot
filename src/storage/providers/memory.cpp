module;
#ifndef _WIN32
#include <stdlib.h>
#include <errno.h>
#endif
module cbot.storage.providers.memory;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.providers.sqlite;
#endif

namespace cbot::storage {

namespace {

using ms = std::chrono::milliseconds;
using record_list = std::vector<std::pair<std::string, record>>;
using space_id = std::uint32_t;
using full_key = std::pair<space_id, std::string>;  // no string concatenation per call

// One shard's part of the memory store: a plain map, touched by that shard's thread only.
class memory_partition {
 public:
  std::optional<record> get(const full_key& key) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    return e ? std::optional(record{e->value, e->version}) : std::nullopt;
  }
  std::uint64_t put(full_key key, std::string value, ms ttl) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);  // before `key` is moved
    return write(std::move(key), std::move(value), ttl, e);
  }
  bool create(full_key key, std::string value, ms ttl) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    if (e) return false;
    write(std::move(key), std::move(value), ttl, nullptr);
    return true;
  }
  bool replace(full_key key, std::string value, std::uint64_t expected, ms ttl) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    if (!e || e->version != expected) return false;
    write(std::move(key), std::move(value), ttl, e);
    return true;
  }
  bool remove(const full_key& key, std::optional<std::uint64_t> expected) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    if (!e || (expected && e->version != *expected)) return false;
    data_.erase(key);
    return true;
  }
  std::int64_t add(full_key key, std::int64_t delta) {
    ops.fetch_add(1, std::memory_order_relaxed);
    std::int64_t n = 0;
    auto* e = find(key);
    if (e) {
      auto [p, ec] = std::from_chars(e->value.data(), e->value.data() + e->value.size(), n);
      if (ec != std::errc() || p != e->value.data() + e->value.size())
        throw storage_error(storage_errc::invalid, std::format("records '{}': add on a value that is not an integer", key.second));
    }
    n += delta;
    auto expires = e ? e->expires : clock::time_point::max();
    auto version = bump(e);
    data_.insert_or_assign(std::move(key), entry{std::to_string(n), expires, version});
    return n;
  }
  // The keys of a space under `prefix`.
  record_list scan(const full_key& prefix) {
    ops.fetch_add(1, std::memory_order_relaxed);
    record_list out;
    auto now = cbot::now();
    for (auto it = data_.lower_bound(prefix);
         it != data_.end() && it->first.first == prefix.first && it->first.second.starts_with(prefix.second); ++it)
      if (it->second.expires > now) out.emplace_back(it->first.second, record{it->second.value, it->second.version});
    return out;
  }

  std::atomic<std::size_t> ops{0};  // operations served (tests: which shard did the work)

 private:
  struct entry {
    std::string value;
    clock::time_point expires;
    std::uint64_t version = 0;
  };
  // A new version, above every version this partition handed out: many writes within one µs may run
  // ahead of the clock, and a key deleted then written again must still get a newer one.
  std::uint64_t bump(const entry* e) {
    high_ = std::max(next_version(e ? e->version : 0), high_ + 1);
    return high_;
  }
  std::uint64_t write(full_key key, std::string value, ms ttl, const entry* old) {
    if (++writes_ % 1024 == 0) std::erase_if(data_, [now = cbot::now()](auto& kv) { return kv.second.expires <= now; });
    auto expires = ttl.count() > 0 ? cbot::now() + ttl : clock::time_point::max();
    auto version = bump(old);
    data_.insert_or_assign(std::move(key), entry{std::move(value), expires, version});
    return version;
  }
  // expired entries are dropped when touched, and swept every 1024 writes
  entry* find(const full_key& key) {
    auto it = data_.find(key);
    if (it == data_.end()) return nullptr;
    // the clock is read only for keys that can expire
    if (it->second.expires != clock::time_point::max() && it->second.expires <= cbot::now()) {
      data_.erase(it);
      return nullptr;
    }
    return &it->second;
  }

  std::map<full_key, entry> data_;
  std::size_t writes_ = 0;
  std::uint64_t high_ = 0;
};

}  // namespace

namespace detail {

struct memory_store {
  explicit memory_store(std::size_t partitions) : parts(std::max<std::size_t>(partitions, 1)) {
#ifdef CBOT_WITH_SQLITE
    sql_file = private_dir() / "memory.db";
#endif
  }
  memory_store(const memory_store&) = delete;
  memory_store& operator=(const memory_store&) = delete;
  ~memory_store() {
    if (sql_file.empty()) return;
    std::error_code ec;  // the database, its WAL files and the directory
    std::filesystem::remove_all(sql_file.parent_path(), ec);
  }

  // A new directory only this user can enter, for the SQL file: the bot's data must not be
  // readable by other local users (the shared temporary directory, a file created 0644).
  static std::filesystem::path private_dir() {
#ifdef _WIN32
    // %TEMP% is per user on Windows; a random name that must not exist yet
    std::random_device rd;
    auto id = (std::uint64_t(rd()) << 32) | rd();
    auto dir = std::filesystem::temp_directory_path() / std::format("cbot-memory-{:016x}", id);
    if (!std::filesystem::create_directory(dir))
      throw storage_error(storage_errc::unavailable, "memory: cannot create a private directory");
    return dir;
#else
    auto tmpl = (std::filesystem::temp_directory_path() / "cbot-memory-XXXXXX").string();
    if (!::mkdtemp(tmpl.data()))  // mode 0700
      throw storage_error(storage_errc::unavailable, std::format("memory: mkdtemp: {}", std::system_category().message(errno)));
    return tmpl;
#endif
  }

  std::size_t owner(const std::string& key, std::optional<std::int64_t> hint) const {
    if (parts.size() == 1) return 0;
    auto k = hint ? *hint : std::int64_t(std::hash<std::string>{}(key));
    return shard_of(k, parts.size());
  }
  // A space's number: the same name gives the same number on every shard.
  std::uint32_t space_of(const std::string& name) {
    std::lock_guard lock(spaces_mtx);
    return spaces.try_emplace(name, std::uint32_t(spaces.size())).first->second;
  }
  // The partition of the calling shard, if it is `p` (1 partition: the only one).
  bool local(std::size_t p) const noexcept { return parts.size() == 1 || p == shard_id(); }

  std::vector<memory_partition> parts;
  std::filesystem::path sql_file;  // empty without SQLite
  std::mutex spaces_mtx;            // open_space from any shard
  std::map<std::string, std::uint32_t> spaces;
};

}  // namespace detail

namespace {

using detail::memory_store;

// The store is shared by every shard and outlives every call, so the remote side gets its address
// as a number (on_shard rejects pointers); it touches only its own partition.
memory_partition& part_at(std::uintptr_t store, std::size_t p) { return reinterpret_cast<memory_store*>(store)->parts[p]; }

template <auto Op, class... A>
auto remote(memory_store& s, std::size_t p, A... args) -> task<std::invoke_result_t<decltype(Op), memory_partition&, A...>> {
  co_return co_await on_shard(
      p, [](std::uintptr_t store, std::size_t part, A... a) { return (part_at(store, part).*Op)(std::move(a)...); },
      reinterpret_cast<std::uintptr_t>(&s), p, std::move(args)...);
}

// Runs Op on the key's partition: at once (a ready op, no frame) when it is the calling shard's.
template <auto Op, class... A>
auto at_owner(memory_store& s, std::size_t p, A... args) -> op<std::invoke_result_t<decltype(Op), memory_partition&, A...>> {
  if (s.local(p)) return (s.parts[p].*Op)(std::move(args)...);
  return remote<Op>(s, p, std::move(args)...);
}

task<record_list> scan_all(memory_store& s, full_key prefix) {
  record_list out;
  for (std::size_t p = 0; p < s.parts.size(); ++p) {
    auto part = s.local(p) ? s.parts[p].scan(prefix) : co_await remote<&memory_partition::scan>(s, p, prefix);
    std::ranges::move(part, std::back_inserter(out));
  }
  std::ranges::sort(out, {}, &std::pair<std::string, record>::first);  // keys are unique across partitions
  co_return out;
}


}  // namespace

// ---- memory_space ----
// The owner is picked by the key alone (with the space's number folded in by the hash of the pair
// would cost a second hash): the same key in two spaces lands on the same shard, which is fine.

op<std::optional<record>> memory_space::get(std::string key, record_opts o) {
  auto p = s_->owner(key, o.shard_hint);
  if (s_->local(p)) return s_->parts[p].get(full_key{id_, std::move(key)});
  return remote<&memory_partition::get>(*s_, p, full_key{id_, std::move(key)});
}
op<std::uint64_t> memory_space::put(std::string key, std::string value, ms ttl, record_opts o) {
  auto p = s_->owner(key, o.shard_hint);
  return at_owner<&memory_partition::put>(*s_, p, full_key{id_, std::move(key)}, std::move(value), ttl);
}
op<bool> memory_space::create(std::string key, std::string value, ms ttl, record_opts o) {
  auto p = s_->owner(key, o.shard_hint);
  return at_owner<&memory_partition::create>(*s_, p, full_key{id_, std::move(key)}, std::move(value), ttl);
}
op<bool> memory_space::replace(std::string key, std::string value, std::uint64_t expected, ms ttl, record_opts o) {
  auto p = s_->owner(key, o.shard_hint);
  return at_owner<&memory_partition::replace>(*s_, p, full_key{id_, std::move(key)}, std::move(value), expected, ttl);
}
op<bool> memory_space::remove(std::string key, std::optional<std::uint64_t> expected, record_opts o) {
  auto p = s_->owner(key, o.shard_hint);
  if (s_->local(p)) return s_->parts[p].remove(full_key{id_, std::move(key)}, expected);
  return remote<&memory_partition::remove>(*s_, p, full_key{id_, std::move(key)}, expected);
}
op<std::int64_t> memory_space::add(std::string key, std::int64_t delta, record_opts o) {
  auto p = s_->owner(key, o.shard_hint);
  return at_owner<&memory_partition::add>(*s_, p, full_key{id_, std::move(key)}, delta);
}
op<std::vector<std::pair<std::string, record>>> memory_space::scan(std::string prefix, record_opts o) {
  if (o.shard_hint || s_->parts.size() == 1) {
    auto p = s_->owner(prefix, o.shard_hint);
    return at_owner<&memory_partition::scan>(*s_, p, full_key{id_, std::move(prefix)});
  }
  return scan_all(*s_, full_key{id_, std::move(prefix)});
}

// ---- memory_provider ----

namespace {

// Inside shards::run: one store per runtime and URL, shared by every shard's open(); outside: new.
std::shared_ptr<memory_store> store_for(const url& u) {
  auto* rt = shards::current();
  if (!rt) return std::make_shared<memory_store>(1);
  static std::mutex m;
  static std::map<std::pair<const void*, std::string>, std::weak_ptr<memory_store>> stores;
  std::lock_guard lock(m);
  auto& w = stores[{rt, u.text}];
  if (auto s = w.lock()) return s;
  auto s = std::make_shared<memory_store>(rt->size());
  w = s;
  return s;
}

}  // namespace

op<memory_space> memory_provider::open_space(space_spec s) { return memory_space(store.get(), store->space_of(s.name)); }
std::filesystem::path memory_provider::sql_file() const { return store->sql_file; }

#ifdef CBOT_WITH_SQLITE
op<sqlite_connection> memory_provider::connect() {
  sqlite_provider sp;
  sp.path = store->sql_file;
  return sp.connect();
}
#endif

task<memory_provider> memory_provider::open(const url& u) {
  if (u.scheme != "memory") throw config_error("storage URL: expected memory");
  memory_provider p;
  p.store = store_for(u);
  co_return p;
}

// ---- the old kv_store (until plan task 17) ----

namespace {

class memory_kv final : public kv_store {
 public:
  explicit memory_kv(std::size_t partitions) : s_(partitions) {}
  std::uint32_t capabilities() const noexcept override {
    return std::uint32_t(capability::ttl) | std::uint32_t(capability::cas);
  }

  task<std::optional<versioned>> get_versioned(std::string key, kv_opts o = {}) override {
    auto r = co_await space().get(std::move(key), ro(o));
    if (!r) co_return std::nullopt;
    co_return versioned{std::move(r->value), r->version};
  }
  task<bool> compare_and_set(std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl = {},
                             kv_opts o = {}) override {
    if (expected == 0) co_return co_await space().create(std::move(key), std::move(json), ttl, ro(o));
    co_return co_await space().replace(std::move(key), std::move(json), expected, ttl, ro(o));
  }
  task<std::optional<std::string>> get(std::string key, kv_opts o = {}) override {
    auto r = co_await space().get(std::move(key), ro(o));
    if (!r) co_return std::nullopt;
    co_return std::move(r->value);
  }
  task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts o = {}) override {
    (void)co_await space().put(std::move(key), std::move(json), ttl, ro(o));
  }
  task<bool> remove(std::string key, kv_opts o = {}) override {
    co_return co_await space().remove(std::move(key), std::nullopt, ro(o));
  }
  task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts o = {}) override {
    auto rs = co_await space().scan(std::move(prefix), ro(o));
    std::vector<std::pair<std::string, std::string>> out;
    for (auto& [k, r] : rs) out.emplace_back(std::move(k), std::move(r.value));
    co_return out;
  }
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) override {
    auto name = key;
    std::int64_t n = 0;
    bool bad = false;
    try {
      n = co_await space().add(std::move(key), by, ro(o));
    } catch (const storage_error&) {
      bad = true;
    }
    if (bad) throw storage_error(std::format("kv '{}': incr on a value that is not an integer", name));
    co_return n;
  }

  std::vector<std::size_t> partition_ops() const {
    std::vector<std::size_t> out;
    for (auto& p : s_.parts) out.push_back(p.ops.load(std::memory_order_relaxed));
    return out;
  }

 private:
  static record_opts ro(const kv_opts& o) { return {.shard_hint = o.shard_hint}; }
  memory_space space() { return memory_space(&s_, 0); }

  memory_store s_;
};

}  // namespace

std::unique_ptr<kv_store> make_memory_kv(std::size_t partitions) { return std::make_unique<memory_kv>(partitions); }

std::vector<std::size_t> memory_partition_ops(const kv_store& kv) {
  return dynamic_cast<const memory_kv&>(kv).partition_ops();
}

}  // namespace cbot::storage
