export module cbot.tg.api:core;
import std;
import cbot.error;
import cbot.log;
import cbot.core;
import cbot.json;
import cbot.http.client;
import cbot.tg.methods;
import :sent_message;
import :methods;

export namespace cbot::tg {

// Sends one HTTP request to the Bot API server; swap it in tests.
using transport = std::move_only_function<task<http::response>(http::request)>;

transport make_transport(http::client& client, std::string base_url = "https://api.telegram.org");

struct no_params {};

// {"ok":..., "result":...} envelope of every Bot API reply.
template <class T>
struct api_response {
  bool ok = false;
  std::optional<T> result;
  std::optional<std::string> description;
  std::optional<int> error_code;
  std::optional<response_parameters> parameters;
};

// A generated params struct: knows its method name and result type (tg::send_message, ...).
template <class P>
concept api_params = requires {
  { P::method } -> std::convertible_to<std::string_view>;
  typename P::result_type;
};

// Outgoing limits (Telegram: ~30 messages/s overall, ~1/s per chat, ~20/min per group). Applied to
// send*/copy*/forward*/edit* calls: each reserves the next free slot in arrival order and waits for it.
// The bot's overall send limit (~30 messages/s), shared by every shard's api: one atomic "next
// free slot", taken with a CAS loop (a token bucket with a burst of one).
class global_rate {
 public:
  // The slot for one send at or after `now`; the next one is `interval` later.
  clock::time_point reserve(clock::time_point now, clock::duration interval) noexcept {
    auto want = now.time_since_epoch().count();
    auto next = next_.load(std::memory_order_relaxed);
    for (;;) {
      auto slot = std::max(want, next);
      if (next_.compare_exchange_weak(next, slot + interval.count(), std::memory_order_relaxed))
        return clock::time_point(clock::duration(slot));
    }
  }
  // The process-wide instance every api uses by default.
  inline static global_rate& process() noexcept {
    static global_rate r;
    return r;
  }

 private:
  std::atomic<clock::rep> next_{std::numeric_limits<clock::rep>::min()};
};

// Per-chat limits (~1/s per chat, ~20/min per group) are kept by each shard's api (a chat is
// pinned to one shard); the global one goes through `global`.
struct rate_limits {
  bool enabled = true;
  std::chrono::milliseconds global_interval{34};
  std::chrono::milliseconds chat_interval{1000};
  std::chrono::milliseconds group_interval{3000};  // chats with negative ids and @channels
  global_rate* global = &global_rate::process();
};

// Every Bot API method:
//   co_await api.send_message({.chat_id = id, .text = "hi"});       // short call; Message -> sent_message
//   co_await api.send(tg::send_photo{...});                         // same, picked by the params type
//   co_await api(tg::send_message{.chat_id = id, .text = "hi"});   // generic: result type from the struct.
// The generic call instantiates JSON code and returns tg::message by value in the caller's module, which
// costs minutes of compile time there; short calls are compiled once, in the library.
class api : public api_methods {
 public:
  api(std::string token, transport t) : token_(std::move(token)), transport_(std::move(t)) {}

  // POST /bot<token>/<method> with `params` as JSON; returns `result` parsed as R.
  // API errors throw api_error("<method>: <description>"); 429 waits retry_after and retries.
  // Parameters are serialized before this returns (nothing dangles); local input_files turn the
  // request into multipart/form-data.
  template <class R, class P = no_params>
  task<R> call(std::string_view method, const P& params = {});

  // Same, untyped: JSON in, JSON text of `result` out.
  task<std::string> call_raw(std::string_view method, std::string json_params);

  // Typed call by params struct; serialized before this returns.
  template <api_params P>
  inline task<typename P::result_type> operator()(const P& params) {
    return call<typename P::result_type>(P::method, params);
  }

  using api_methods::send;

  // --- receiving files ---
  task<std::string> download(std::string file_id);
  task<void> download(std::string file_id, std::filesystem::path to);

  inline const std::string& token() const noexcept { return token_; }

  rate_limits limits;
  // Chats the limiter currently remembers (for tests: it forgets the ones whose slot has passed).
  inline std::size_t tracked_chats() const noexcept { return chat_next_.size(); }
  // Filled into every method that has an unset `parse_mode` ("HTML", "MarkdownV2"; "" = none).
  std::string default_parse_mode;
  // Direct access to the transport (file downloads).
  inline task<http::response> raw_request(http::request r) { return transport_(std::move(r)); }

 private:
  friend class api_methods;
  template <api_params P>
  inline task<sent_message> send_impl(const P& params) {
    return wrap_sent(call<message>(P::method, params));
  }
  template <class R>
  task<R> perform(std::string method, http::request req, std::optional<clock::time_point> not_before = {});
  // Reserves a send slot for `method` (to `chat`, if known); nullopt = not rate limited.
  std::optional<clock::time_point> reserve(std::string_view method, const chat_id_t* chat);
  template <class P>
  http::request build_request(std::string_view method, const P& params);
  template <class P>
  http::request serialize_request(std::string_view method, const P& params);
  task<sent_message> wrap_sent(task<message> t);
  http::request make_request(std::string_view method, std::string json_body, upload_collector files);

  std::string token_;
  transport transport_;
  std::unordered_map<std::string, clock::time_point> chat_next_;
  clock::time_point last_sweep_{};
};

}  // namespace cbot::tg

namespace cbot::tg {

constexpr int max_retries = 3;

[[noreturn]] void throw_api_error(std::string_view method, std::string_view description, int code,
                                  std::optional<int> retry_after) {
  // the usual cause: user text echoed with parse_mode set
  std::string_view hint = description.contains("can't parse entities")
                              ? " (text contains markup characters: wrap user input in html())"
                              : "";
  throw api_error(std::format("{}: {}{}", method, description, hint), code, retry_after);
}

template <class R>
task<R> api::perform(std::string method, http::request req, std::optional<clock::time_point> not_before) {
  if (not_before) {
    auto wait = std::chrono::ceil<std::chrono::milliseconds>(*not_before - cbot::now());
    if (wait.count() > 0) co_await sleep(wait);
  }
  for (int attempt = 0;; ++attempt) {
    auto resp = co_await transport_(req);
    auto env = json::parse<api_response<R>>(resp.body);
    if (!env) {
      // not a Bot API envelope (proxy error page, 5xx, ...)
      throw_api_error(method, std::format("HTTP {} {}: {}", resp.status, resp.reason, env.error()), resp.status,
                      std::nullopt);
    }
    if (env->ok && env->result) co_return std::move(*env->result);
    auto code = env->error_code.value_or(resp.status);
    std::optional<int> retry;
    if (env->parameters) retry = env->parameters->retry_after;
    if (code == 429 && retry && attempt < max_retries) {
      log::warn("{}: rate limited, retrying in {} s", method, *retry);
      co_await sleep(std::chrono::seconds(*retry));
      continue;
    }
    throw_api_error(method, env->description.value_or(env->ok ? "missing result" : "unknown error"), code, retry);
  }
}

template <class P>
http::request api::build_request(std::string_view method, const P& params) {
  if constexpr (std::copy_constructible<P> &&
                requires { requires std::same_as<decltype(P::parse_mode), std::optional<std::string>>; }) {
    if (!default_parse_mode.empty() && !params.parse_mode) {
      auto with_mode = params;
      with_mode.parse_mode = default_parse_mode;
      return serialize_request(method, with_mode);
    }
  }
  return serialize_request(method, params);
}

template <class P>
http::request api::serialize_request(std::string_view method, const P& params) {
  upload_collector files;
  begin_upload(files);
  std::string body;
  try {
    body = json::serialize(params);
  } catch (...) {
    end_upload();
    throw;
  }
  end_upload();
  return make_request(method, std::move(body), std::move(files));
}

template <class R, class P>
task<R> api::call(std::string_view method, const P& params) {
  const chat_id_t* chat = nullptr;
  if constexpr (requires { params.chat_id; }) {
    using C = std::remove_cvref_t<decltype(params.chat_id)>;
    if constexpr (std::same_as<C, chat_id_t>)
      chat = &params.chat_id;
    else if constexpr (std::same_as<C, std::optional<chat_id_t>>)
      chat = params.chat_id ? &*params.chat_id : nullptr;
  }
  auto slot = reserve(method, chat);
  return perform<R>(std::string(method), build_request(method, params), slot);
}

}  // namespace cbot::tg
