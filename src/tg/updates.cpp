module cbot.tg.updates;
import std;
import cbot.error;
import cbot.log;
import cbot.json;
import cbot.net;
import cbot.net.socket;
import cbot.http.server;
import cbot.tg.api;

namespace cbot::tg {

namespace {

struct get_updates_params {
  std::optional<std::int64_t> offset;
  int timeout = 30;
};
struct delete_webhook_params {
  bool drop_pending_updates = false;
};
struct set_webhook_params {
  std::string url;
  std::string secret_token;
};
struct update_id_only {
  std::int64_t update_id = 0;
};

void deliver(update_sink& sink, update u, std::string raw) {
  try {
    sink(std::move(u), std::move(raw));
  } catch (...) {
    log::exception(std::current_exception());
  }
}

std::string random_secret() {
  static constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
  std::random_device rd;
  std::uniform_int_distribution<std::size_t> pick(0, alphabet.size() - 1);
  std::string s(32, ' ');
  for (auto& c : s) c = alphabet[pick(rd)];
  return s;
}

// Compare without an early exit so response timing does not reveal the secret.
bool same_secret(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

http::response status(int code, std::string_view reason) { return {code, std::string(reason), {}, {}}; }

}  // namespace

net::task<void> run_polling(api& bot, update_sink sink, polling_options opts) {
  co_await bot.call<bool>("deleteWebhook", delete_webhook_params{});
  std::optional<std::int64_t> offset;
  while (!opts.stop.stop_requested()) {
    std::vector<json::raw_json> batch;
    bool failed = false;
    try {
      batch = co_await bot.call<std::vector<json::raw_json>>("getUpdates", get_updates_params{offset, opts.timeout_s});
    } catch (const api_error& e) {
      if (e.code == 401 || e.code == 404) throw;  // bad token: retrying cannot help
      log::warn("getUpdates failed: {}", e.what());
      failed = true;
    } catch (const net_error& e) {
      log::warn("getUpdates failed: {}", e.what());
      failed = true;
    } catch (const tls_error& e) {
      log::warn("getUpdates failed: {}", e.what());
      failed = true;
    } catch (const http_error& e) {
      log::warn("getUpdates failed: {}", e.what());
      failed = true;
    }
    if (failed) {
      co_await net::sleep(opts.backoff);
      continue;
    }
    for (auto& raw : batch) {
      auto id = json::parse<update_id_only>(raw.text);
      if (!id) {
        log::warn("update without update_id skipped: {}", id.error());
        continue;
      }
      offset = id->update_id + 1;  // advance even if handling fails, or one bad update loops forever
      auto u = json::parse<update>(raw.text);
      if (!u) {
        log::warn("update {} not understood: {}", id->update_id, u.error());
        continue;
      }
      deliver(sink, std::move(*u), std::move(raw.text));
      if (opts.stop.stop_requested()) co_return;
    }
  }
}

webhook_receiver::webhook_receiver(api& bot, webhook_config cfg, update_sink sink)
    : api_(bot),
      cfg_(std::move(cfg)),
      sink_(std::move(sink)),
      listener_(net::tcp_listener::bind(cfg_.listen_host, cfg_.listen_port)),
      server_([this](http::request r) { return handle(std::move(r)); }) {
  if (cfg_.secret.empty()) cfg_.secret = random_secret();
}

net::task<void> webhook_receiver::run() {
  co_await api_.call<bool>("setWebhook", set_webhook_params{cfg_.url, cfg_.secret});
  log::info("webhook registered: {} -> {}:{}", cfg_.url, cfg_.listen_host, port());
  co_await server_.serve(listener_);
}

net::task<http::response> webhook_receiver::handle(http::request req) {
  if (req.method != "POST") co_return status(405, "Method Not Allowed");
  auto h = req.hdrs.find("x-telegram-bot-api-secret-token");
  if (h == req.hdrs.end() || !same_secret(h->second, cfg_.secret)) co_return status(401, "Unauthorized");
  auto u = json::parse<update>(req.body);
  if (!u) {
    log::warn("webhook: bad update: {}", u.error());
    co_return status(400, "Bad Request");
  }
  deliver(sink_, std::move(*u), std::move(req.body));
  co_return status(200, "OK");
}

}  // namespace cbot::tg
