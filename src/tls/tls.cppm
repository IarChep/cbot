export module cbot.tls;
export import cbot.tls.config;
import std;
import cbot.error;
import cbot.net;
import cbot.net.socket;
#if defined(CBOT_TLS_SCHANNEL)
import cbot.tls.schannel;
#elif defined(CBOT_TLS_OPENSSL)
import cbot.tls.openssl;
#elif defined(CBOT_TLS_MBEDTLS)
import cbot.tls.mbedtls;
#elif defined(CBOT_TLS_WOLFSSL)
import cbot.tls.wolfssl;
#else
#error "no TLS backend selected (CBOT_TLS)"
#endif

export namespace cbot::tls {

#if defined(CBOT_TLS_SCHANNEL)
using default_engine = schannel_engine;
#elif defined(CBOT_TLS_OPENSSL)
using default_engine = openssl_engine;
#elif defined(CBOT_TLS_MBEDTLS)
using default_engine = mbedtls_engine;
#elif defined(CBOT_TLS_WOLFSSL)
using default_engine = wolfssl_engine;
#endif

// TLS client stream over an async TCP socket; the engine is chosen at build time.
static_assert(tls_engine<default_engine>, "the TLS backend must implement tls_engine");

class tls_stream {
 public:
  tls_stream() = default;

  static net::task<tls_stream> connect(net::tcp_socket sock, std::string host, const tls_config& cfg) {
    tls_stream t;
    t.sock_ = std::move(sock);
    t.eng_ = std::make_unique<default_engine>(host, cfg);
    for (;;) {
      bool done = t.eng_->handshake(t.in_, t.out_);
      co_await t.flush();
      if (done) break;
      if (!co_await t.fill()) throw tls_error(std::format("{}: connection closed during handshake", host));
    }
    co_return t;
  }

  // Returns 0 at end of stream.
  net::task<std::size_t> read(std::span<char> dst) {
    for (;;) {
      if (auto n = eng_->decrypt(in_, dst)) co_return *n;
      // shortcut: EOF without close_notify is reported as a normal end; HTTP framing catches truncation
      if (!co_await fill()) co_return 0;
    }
  }

  net::task<void> write_all(std::string_view src) {
    eng_->encrypt(std::span(src.data(), src.size()), out_);
    co_await flush();
  }

  void set_timeout(std::chrono::milliseconds t) noexcept { sock_.set_timeout(t); }
  bool is_open() const noexcept { return sock_.is_open(); }
  // Idle keep-alive check: no buffered ciphertext (e.g. close_notify) and the socket is quiet.
  bool idle_alive() const noexcept { return in_.empty() && sock_.idle_alive(); }

 private:
  net::task<void> flush() {
    if (out_.empty()) co_return;
    co_await sock_.write_all(out_);
    out_.clear();
  }
  net::task<bool> fill() {
    std::array<char, 16 * 1024> buf;
    auto n = co_await sock_.read(buf);
    in_.append(buf.data(), n);
    co_return n > 0;
  }

  net::tcp_socket sock_;
  std::unique_ptr<default_engine> eng_;  // heap: engines may hold self-pointers (I/O callbacks)
  std::string in_;          // ciphertext received, not yet consumed
  std::string out_;         // ciphertext waiting to be sent
};


}  // namespace cbot::tls
