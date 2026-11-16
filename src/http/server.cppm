export module cbot.http.server;
import std;
import cbot.net;
import cbot.net.socket;
export import cbot.http.message;

export namespace cbot::http {

// Minimal HTTP/1.1 server (webhook receiver). Each connection runs in its own coroutine.
// Bad requests get 400, oversized bodies 413, handler exceptions 500; the server keeps going.
class server {
 public:
  using handler = std::move_only_function<net::task<response>(request)>;

  explicit server(handler h, std::size_t max_body = 1u << 20) : h_(std::move(h)), max_body_(max_body) {}

  net::task<void> serve(net::tcp_listener& listener);

  std::chrono::milliseconds idle_timeout{std::chrono::seconds(30)};

 private:
  net::task<void> session(net::tcp_socket s);

  handler h_;
  std::size_t max_body_;
};

}  // namespace cbot::http
