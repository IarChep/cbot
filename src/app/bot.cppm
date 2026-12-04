export module cbot.app;
import std;
import cbot.core;
import cbot.tg.api;
export import cbot.config;
export import cbot.bot.router;

export namespace cbot {

// The whole bot: routes (it is a router), texts, jobs, storage, and run() that does the rest:
// event loop, Ctrl+C, HTTP/TLS, storage, migrations, getMe, the command menu, polling or webhook.
//   bot b(load_config());
//   b.command("start", [](context& c) { return "Hi!"; });
//   return b.run();
class bot : public router, public bot_base {
 public:
  explicit bot(config cfg);
  explicit bot(std::string token);  // everything else default: polling, storage "sqlite:cbot.db"
  ~bot();
  bot(const bot&) = delete;
  bot& operator=(const bot&) = delete;

  // Blocks until stopped. 0 = clean stop (Ctrl+C: the first waits up to 10 s for running handlers,
  // the second stops at once), 1 = error (already logged; a config error as one line).
  int run();

  // Run in the bot's loop after storage is open and before / after updates are handled.
  bot& on_startup(std::move_only_function<task<void>(bot&)> f);
  bot& on_shutdown(std::move_only_function<task<void>(bot&)> f);
  // SQL migrations applied at start (see database::migrate): only ever append steps.
  bot& migrate(std::vector<std::string> steps);

  const config& settings() const noexcept;

 protected:
  // Per-shard extension points (cbot::app's modules). Not on the hot path: once per run and shard.
  struct shard_hooks {
    std::function<void(std::size_t shards)> prepare;  // before any shard starts
    // in the shard's thread, storage open, before updates come; `services` is the shard's
    std::function<task<void>(std::size_t shard, services& s)> start;
    std::function<task<void>(std::size_t shard)> stop;  // before the shard's storage closes
  };
  shard_hooks hooks_;

 private:
  struct impl;
  struct shard_parts;
  task<void> serve(impl& p, std::size_t shard);
  task<void> serve_shard(impl& p, std::size_t shard, shard_parts& s);
  std::unique_ptr<impl> p_;
};

}  // namespace cbot
