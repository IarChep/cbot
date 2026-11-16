export module cbot.storage.memory;
import std;
import cbot.net;
import cbot.storage;

namespace cbot::storage {

// In-process map; nothing survives a restart. Zero dependencies, good for tests and demos.
class memory_kv final : public kv_store {
 public:
  net::task<std::optional<std::string>> get(std::string key) override {
    auto it = data_.find(key);
    co_return it == data_.end() ? std::nullopt : std::optional(it->second);
  }
  net::task<void> set(std::string key, std::string json) override {
    data_.insert_or_assign(std::move(key), std::move(json));
    co_return;
  }
  net::task<bool> remove(std::string key) override { co_return data_.erase(key) > 0; }
  net::task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix) override {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto it = data_.lower_bound(prefix); it != data_.end() && it->first.starts_with(prefix); ++it)
      out.emplace_back(*it);
    co_return out;
  }

 private:
  std::map<std::string, std::string> data_;
};

}  // namespace cbot::storage

export namespace cbot::storage {
std::unique_ptr<kv_store> make_memory_kv() { return std::make_unique<memory_kv>(); }
}  // namespace cbot::storage
