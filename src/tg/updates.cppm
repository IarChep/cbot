export module cbot.tg.updates;
import std;
import cbot.net;
import cbot.net.socket;
import cbot.http.server;
import cbot.tg.api;

export namespace cbot::tg {

// Receives every update (typed + its raw JSON). Called on the loop thread; it decides how to run
// the handling (the bot spawns a coroutine per update). Exceptions are logged and swallowed.
using update_sink = std::move_only_function<void(update, std::string raw)>;

struct polling_options {
  int timeout_s = 30;                                         // long-poll wait on Telegram's side
  std::chrono::milliseconds backoff = std::chrono::seconds(3);  // pause after a failed request
  std::stop_token stop;                                       // ends the loop after the current batch
};

// Long polling. Removes any webhook first. Network and server errors are logged and retried after
// `backoff`; an invalid token (401/404) is rethrown. Runs until `opts.stop` is requested.
net::task<void> run_polling(api& bot, update_sink sink, polling_options opts = {});

struct webhook_config {
  std::string url;                       // public HTTPS URL (e.g. the tunnel's)
  std::string listen_host = "127.0.0.1";  // numeric IP
  std::uint16_t listen_port = 8080;       // 0 = any free port
  std::string secret;                    // empty = random 32 chars
};

// Webhook: local HTTP server behind a TLS-terminating tunnel. Only requests carrying the
// X-Telegram-Bot-Api-Secret-Token header with our secret are accepted (else 401).
class webhook_receiver {
 public:
  webhook_receiver(api& bot, webhook_config cfg, update_sink sink);
  webhook_receiver(const webhook_receiver&) = delete;
  webhook_receiver& operator=(const webhook_receiver&) = delete;

  std::uint16_t port() const { return listener_.port(); }
  const std::string& secret() const noexcept { return cfg_.secret; }

  // Registers the webhook (setWebhook) and serves until the loop stops.
  net::task<void> run();

 private:
  net::task<http::response> handle(http::request req);

  api& api_;
  webhook_config cfg_;
  update_sink sink_;
  net::tcp_listener listener_;
  http::server server_;
};

}  // namespace cbot::tg
