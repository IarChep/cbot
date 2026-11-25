module cbot.storage.providers.memory;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;

namespace cbot::storage {

// One shard's part of the memory store: a plain map, touched by that shard's thread only.
class memory_partition {
 public:
  std::optional<std::string> get(std::string key) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    return e ? std::optional(e->value) : std::nullopt;
  }
  void set(std::string key, std::string json, std::chrono::seconds ttl) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);  // before `key` is moved
    write(std::move(key), std::move(json), ttl, e);
  }
  std::optional<versioned> get_versioned(std::string key) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    return e ? std::optional(versioned{e->value, e->version}) : std::nullopt;
  }
  bool compare_and_set(std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl) {
    ops.fetch_add(1, std::memory_order_relaxed);
    auto* e = find(key);
    if ((e ? e->version : 0) != expected) return false;
    write(std::move(key), std::move(json), ttl, e);
    return true;
  }
  bool remove(std::string key) {
    ops.fetch_add(1, std::memory_order_relaxed);
    bool live = find(key) != nullptr;
    data_.erase(key);
    return live;
  }
  std::vector<std::pair<std::string, std::string>> scan(std::string prefix) {
    ops.fetch_add(1, std::memory_order_relaxed);
    std::vector<std::pair<std::string, std::string>> out;
    auto now = cbot::now();
    for (auto it = data_.lower_bound(prefix); it != data_.end() && it->first.starts_with(prefix); ++it)
      if (it->second.expires > now) out.emplace_back(it->first, it->second.value);
    return out;
  }
  std::int64_t incr(std::string key, std::int64_t by) {
    ops.fetch_add(1, std::memory_order_relaxed);
    std::int64_t n = 0;
    auto* e = find(key);
    if (e) {
      auto [p, ec] = std::from_chars(e->value.data(), e->value.data() + e->value.size(), n);
      if (ec != std::errc() || p != e->value.data() + e->value.size())
        throw storage_error(std::format("kv '{}': incr on a value that is not an integer", key));
    }
    n += by;
    auto expires = e ? e->expires : clock::time_point::max();
    auto version = bump(e);
    data_.insert_or_assign(std::move(key), entry{std::to_string(n), expires, version});
    return n;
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
  void write(std::string key, std::string json, std::chrono::seconds ttl, const entry* old) {
    if (++writes_ % 1024 == 0) std::erase_if(data_, [now = cbot::now()](auto& kv) { return kv.second.expires <= now; });
    auto expires = ttl.count() > 0 ? cbot::now() + ttl : clock::time_point::max();
    auto version = bump(old);
    data_.insert_or_assign(std::move(key), entry{std::move(json), expires, version});
  }
  // expired entries are dropped when touched, and swept every 1024 writes
  entry* find(const std::string& key) {
    auto it = data_.find(key);
    if (it == data_.end()) return nullptr;
    if (it->second.expires <= cbot::now()) {
      data_.erase(it);
      return nullptr;
    }
    return &it->second;
  }

  std::map<std::string, entry> data_;
  std::size_t writes_ = 0;
  std::uint64_t high_ = 0;
};

// The store: a partition per shard; scan() without a hint visits every partition.
class memory_kv final : public kv_store {
 public:
  explicit memory_kv(std::size_t partitions) : parts_(std::max<std::size_t>(partitions, 1)) {}
  std::uint32_t capabilities() const noexcept override {
    return std::uint32_t(capability::ttl) | std::uint32_t(capability::cas);
  }

  task<std::optional<versioned>> get_versioned(std::string key, kv_opts o = {}) override {
    auto p = owner(key, o);
    return run_at<&memory_partition::get_versioned>(p, std::move(key));
  }
  task<bool> compare_and_set(std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl = {},
                             kv_opts o = {}) override {
    auto p = owner(key, o);
    return run_at<&memory_partition::compare_and_set>(p, std::move(key), expected, std::move(json), ttl);
  }
  task<std::optional<std::string>> get(std::string key, kv_opts o = {}) override {
    auto p = owner(key, o);
    return run_at<&memory_partition::get>(p, std::move(key));
  }
  task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts o = {}) override {
    auto p = owner(key, o);
    return run_at<&memory_partition::set>(p, std::move(key), std::move(json), ttl);
  }
  task<bool> remove(std::string key, kv_opts o = {}) override {
    auto p = owner(key, o);
    return run_at<&memory_partition::remove>(p, std::move(key));
  }
  task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts o = {}) override {
    if (o.shard_hint || parts_.size() == 1) {
      auto p = owner(prefix, o);
      co_return co_await run_at<&memory_partition::scan>(p, std::move(prefix));
    }
    std::vector<std::pair<std::string, std::string>> out;
    for (std::size_t p = 0; p < parts_.size(); ++p) {
      auto part = co_await run_at<&memory_partition::scan>(p, prefix);
      std::ranges::move(part, std::back_inserter(out));
    }
    std::ranges::sort(out);  // keys are unique across partitions
    co_return out;
  }
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) override {
    auto p = owner(key, o);
    return run_at<&memory_partition::incr>(p, std::move(key), by);
  }

  std::vector<std::size_t> partition_ops() const {
    std::vector<std::size_t> out;
    for (auto& p : parts_) out.push_back(p.ops.load(std::memory_order_relaxed));
    return out;
  }

 private:
  std::size_t owner(const std::string& key, const kv_opts& o) const {
    if (parts_.size() == 1) return 0;
    auto k = o.shard_hint ? *o.shard_hint : std::int64_t(std::hash<std::string>{}(key));
    return shard_of(k, parts_.size());
  }

  // The store is one object for the whole process and outlives every call, so the remote side
  // gets its address as a number (on_shard rejects pointers); it touches only its own partition.
  static memory_partition& at(std::uintptr_t self, std::size_t p) {
    return reinterpret_cast<memory_kv*>(self)->parts_[p];
  }

  template <auto Op, class... A>
  task<std::invoke_result_t<decltype(Op), memory_partition&, A...>> run_at(std::size_t p, A... args) {
    if (p == shard_id()) co_return (parts_[p].*Op)(std::move(args)...);
    co_return co_await on_shard(
        p, [](std::uintptr_t self, std::size_t part, A... a) { return (at(self, part).*Op)(std::move(a)...); },
        reinterpret_cast<std::uintptr_t>(this), p, std::move(args)...);
  }

  std::vector<memory_partition> parts_;
};

std::unique_ptr<kv_store> make_memory_kv(std::size_t partitions) { return std::make_unique<memory_kv>(partitions); }

std::vector<std::size_t> memory_partition_ops(const kv_store& kv) {
  return dynamic_cast<const memory_kv&>(kv).partition_ops();
}

}  // namespace cbot::storage
