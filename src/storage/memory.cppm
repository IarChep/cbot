export module cbot.storage.memory;
import std;
import cbot.error;
import cbot.net;
import cbot.storage;

namespace cbot::storage {

// In-process map; nothing survives a restart. Zero dependencies, good for tests and demos.
class memory_kv final : public kv_store {
 public:
  net::task<std::optional<std::string>> get(std::string key) override {
    auto* e = find(key);
    co_return e ? std::optional(e->value) : std::nullopt;
  }
  net::task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}) override {
    if (++writes_ % 1024 == 0) std::erase_if(data_, [now = net::clock::now()](auto& kv) { return kv.second.expires <= now; });
    auto expires = ttl.count() > 0 ? net::clock::now() + ttl : net::clock::time_point::max();
    data_.insert_or_assign(std::move(key), entry{std::move(json), expires});
    co_return;
  }
  net::task<bool> remove(std::string key) override {
    bool live = find(key) != nullptr;
    data_.erase(key);
    co_return live;
  }
  net::task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) override {
    std::vector<std::pair<std::string, std::string>> out;
    auto now = net::clock::now();
    for (auto it = data_.lower_bound(prefix); it != data_.end() && it->first.starts_with(prefix); ++it)
      if (it->second.expires > now) out.emplace_back(it->first, it->second.value);
    co_return out;
  }
  net::task<std::int64_t> incr(std::string key, std::int64_t by = 1) override {
    std::int64_t n = 0;
    auto* e = find(key);
    if (e) {
      auto [p, ec] = std::from_chars(e->value.data(), e->value.data() + e->value.size(), n);
      if (ec != std::errc() || p != e->value.data() + e->value.size())
        throw storage_error(std::format("kv '{}': incr on a value that is not an integer", key));
    }
    n += by;
    auto expires = e ? e->expires : net::clock::time_point::max();
    data_.insert_or_assign(std::move(key), entry{std::to_string(n), expires});
    co_return n;
  }

 private:
  struct entry {
    std::string value;
    net::clock::time_point expires;
  };
  // expired entries are dropped when touched, and swept every 1024 writes
  entry* find(const std::string& key) {
    auto it = data_.find(key);
    if (it == data_.end()) return nullptr;
    if (it->second.expires <= net::clock::now()) {
      data_.erase(it);
      return nullptr;
    }
    return &it->second;
  }

  std::map<std::string, entry> data_;
  std::size_t writes_ = 0;
};

}  // namespace cbot::storage

export namespace cbot::storage {
std::unique_ptr<kv_store> make_memory_kv() { return std::make_unique<memory_kv>(); }
}  // namespace cbot::storage
