export module cbot.app;
import std;
import cbot.core;
import cbot.tg.api;
export import cbot.config;
export import cbot.bot.router;

export namespace cbot {

namespace detail {

// What cbot::bot<^^roots> runs (not the user's entry point): event loop, Ctrl+C, HTTP/TLS, storage,
// getMe, the command menu, polling or webhook, and the per-shard hooks that make the modules.
class runtime : public bot_base {
 public:
  explicit runtime(config cfg);
  explicit runtime(std::string token);  // everything else default: polling, storage "sqlite:cbot.db"
  ~runtime();
  runtime(const runtime&) = delete;
  runtime& operator=(const runtime&) = delete;

  // Blocks until stopped. 0 = clean stop (Ctrl+C: the first waits up to 10 s for running handlers,
  // the second stops at once), 1 = error (already logged; a config error as one line).
  int run();

  const config& settings() const noexcept;

 protected:
  // Per-shard extension points (cbot::bot's modules). Not on the hot path: once per run and shard.
  struct shard_hooks {
    std::function<void(std::size_t shards)> prepare;  // before any shard starts
    // in the shard's thread, storage open, before updates come; `services` is the shard's
    std::function<task<void>(std::size_t shard, services& s)> start;
    std::function<task<void>(std::size_t shard)> stop;  // before the shard's storage closes
  };
  shard_hooks hooks_;
  // Final before the shards take updates (shard 0 adds the cancel and help commands, then lets the
  // others start); read-only afterwards, shared by the shards.
  router routes_;

 private:
  struct impl;
  struct shard_parts;
  task<void> serve(impl& p, std::size_t shard);
  task<void> serve_shard(impl& p, std::size_t shard, shard_parts& s);
  std::unique_ptr<impl> p_;
};

}  // namespace detail

}  // namespace cbot
