export module cbot.http.client;
import std;
import cbot.net;
import cbot.net.socket;
import cbot.tls;
export import cbot.tls.config;  // tls_config appears in client's constructor
export import cbot.http.message;

export namespace cbot::http {

struct origin {
  bool tls = true;
  std::string host;
  std::uint16_t port = 443;
  auto operator<=>(const origin&) const = default;
};

// "https://host[:port]" or "http://host[:port]"; any path is ignored.
origin parse_origin(std::string_view url);

// HTTP/1.1 client with a keep-alive connection pool per origin. One loop thread only.
class client {
 public:
  explicit client(tls::tls_config cfg = {}, std::size_t max_connections_per_origin = 4)
      : cfg_(std::move(cfg)), max_conns_(max_connections_per_origin) {}

  // Idle connections are checked before reuse (peer closed? idle too long?) and replaced.
  // If a reused connection still fails before any response byte, the request is retried once on
  // a fresh connection — but only when that cannot repeat a side effect: idempotent methods, or
  // requests that were not completely sent (RFC 9110 §9.2.2). A POST that went out is never resent.
  net::task<response> send(const origin& o, request req);

  std::chrono::milliseconds read_timeout{std::chrono::seconds(60)};  // long poll is 30 s + margin
  std::chrono::milliseconds idle_timeout{std::chrono::seconds(30)};  // older idle connections are dropped
  std::size_t max_body = 64u << 20;

 private:
  struct connection {
    std::variant<net::tcp_socket, tls::tls_stream> stream;
    std::string buf;
    net::clock::time_point idle_since{};
  };
  struct attempt_state {
    bool sent_all = false;   // the whole request reached the socket
    bool got_bytes = false;  // any part of the response arrived
  };
  struct pool {
    std::vector<std::unique_ptr<connection>> idle;
    std::size_t open = 0;
    std::deque<std::coroutine_handle<>> waiters;
  };

  net::task<std::unique_ptr<connection>> acquire(const origin& o, bool& reused);
  void release(const origin& o, std::unique_ptr<connection> c, bool keep);
  net::task<response> exchange(connection& c, const origin& o, const request& req, attempt_state& st);

  tls::tls_config cfg_;
  std::size_t max_conns_;
  std::map<origin, pool> pools_;
};

}  // namespace cbot::http
