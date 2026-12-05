// The SIEVE eviction algorithm (Zhang et al., "SIEVE is Simpler than LRU", NSDI'24; reference:
// libCacheSim, cache/eviction/Sieve.c), with pinning as in that reference: a FIFO queue, new entries
// at the head with visited = false; a hit sets visited and moves nothing; to evict, the hand walks
// from where it stopped towards the head (from the tail at first, and again after the head): a
// visited entry is cleared and passed, an unvisited one is evicted. A pinned entry (a manager's turn,
// load or unwritten change) is passed without touching its bit, and never evicted: when every entry
// is pinned the cache grows past its capacity until entries are unpinned.
export module cbot.manager.sieve;
import std;

export namespace cbot::detail {

template <class K, class V>
class sieve_cache {
 public:
  explicit sieve_cache(std::size_t capacity) : capacity_(capacity) { contract_assert(capacity > 0); }
  sieve_cache(const sieve_cache&) = delete;
  sieve_cache& operator=(const sieve_cache&) = delete;

  // The entry, marked visited; nullptr if absent.
  inline V* find(const K& k) noexcept {
    auto it = map_.find(k);
    if (it == map_.end()) return nullptr;
    it->second.visited = true;
    return &it->second.value;
  }
  // Without marking it visited (the manager's own bookkeeping).
  inline V* peek(const K& k) noexcept {
    auto it = map_.find(k);
    return it == map_.end() ? nullptr : &it->second.value;
  }

  // Stores v under k: a present key's value is replaced in place; a new one evicts first while the
  // cache is full and an unpinned entry is left.
  V& insert(const K& k, V v) {
    if (auto it = map_.find(k); it != map_.end()) {
      it->second.value = std::move(v);
      return it->second.value;
    }
    while (map_.size() >= capacity_ && evict_one()) {
    }
    auto [it, fresh] = map_.try_emplace(k);
    node& n = it->second;
    n.key = &it->first;
    n.value = std::move(v);
    n.next = head_;  // the head is the newest
    if (head_) head_->prev = &n;
    head_ = &n;
    if (!tail_) tail_ = &n;
    return n.value;
  }

  bool erase(const K& k) noexcept {
    auto it = map_.find(k);
    if (it == map_.end()) return false;
    unlink(&it->second);
    map_.erase(it);
    return true;
  }

  // Counted: an entry pinned twice needs two unpins; an unpin of an unpinned entry does nothing.
  inline void pin(const K& k) noexcept {
    if (auto it = map_.find(k); it != map_.end()) ++it->second.pins;
  }
  inline void unpin(const K& k) noexcept {
    if (auto it = map_.find(k); it != map_.end() && it->second.pins > 0) --it->second.pins;
  }

  inline bool pinned(const K& k) const noexcept {
    auto it = map_.find(k);
    return it != map_.end() && it->second.pins > 0;
  }
  std::size_t size() const noexcept { return map_.size(); }
  std::size_t capacity() const noexcept { return capacity_; }

  std::function<void(const K&, V&)> on_evict;  // called just before an entry is evicted

  // Every entry, in no particular order (the manager's flush and preload).
  template <class F>
  void for_each(F&& f) {
    for (auto& [k, n] : map_) f(k, n.value);
  }

 private:
  struct node {
    const K* key = nullptr;
    V value{};
    node* prev = nullptr;  // towards the head (newer)
    node* next = nullptr;  // towards the tail (older)
    bool visited = false;
    std::uint32_t pins = 0;
  };

  void unlink(node* n) noexcept {
    if (hand_ == n) hand_ = n->prev;
    (n->prev ? n->prev->next : head_) = n->next;
    (n->next ? n->next->prev : tail_) = n->prev;
  }

  // One victim, as the reference's Sieve_evict; false if every entry is pinned.
  bool evict_one() {
    if (!tail_) return false;
    node* n = hand_ ? hand_ : tail_;
    std::size_t budget = map_.size() + 1;  // pinned steps: an all-pinned queue ends the walk
    for (;;) {
      if (n->pins > 0) {
        if (--budget == 0) return false;
      } else if (n->visited) {
        n->visited = false;
      } else {
        break;
      }
      n = n->prev ? n->prev : tail_;
    }
    hand_ = n->prev;
    if (on_evict) on_evict(*n->key, n->value);
    K key = *n->key;
    unlink(n);
    map_.erase(key);
    return true;
  }

  std::size_t capacity_;
  std::unordered_map<K, node> map_;  // node addresses are stable (node-based container)
  node* head_ = nullptr;
  node* tail_ = nullptr;
  node* hand_ = nullptr;  // where the last eviction stopped; nullptr = start at the tail
};

}  // namespace cbot::detail
