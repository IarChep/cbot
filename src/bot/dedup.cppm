// Telegram may deliver an update twice (webhook retries, a polling restart): remember the last
// update ids and drop repeats.
export module cbot.bot.dedup;
import std;

export namespace cbot {

// The last `window` update ids (in memory only). Ids <= 0 (unset, tests) are never dropped.
class update_dedup {
 public:
  explicit update_dedup(std::size_t window = 4096) : ring_(std::max<std::size_t>(window, 1)) {}

  // false for an id seen among the last `window` ones
  inline bool first_time(std::int64_t update_id) {
    if (update_id <= 0) return true;
    if (seen_.contains(update_id)) {
      ++dropped_;
      return false;
    }
    if (auto& old = ring_[next_]; old > 0) seen_.erase(old);
    ring_[next_] = update_id;
    next_ = (next_ + 1) % ring_.size();
    seen_.insert(update_id);
    return true;
  }
  inline std::uint64_t dropped() const noexcept { return dropped_; }

 private:
  std::vector<std::int64_t> ring_;  // oldest is overwritten first
  std::size_t next_ = 0;
  std::unordered_set<std::int64_t> seen_;
  std::uint64_t dropped_ = 0;
};

}  // namespace cbot
