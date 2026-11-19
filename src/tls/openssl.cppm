module;
#ifdef _WIN32
#include "../core/win/win32.h"
#endif
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509_vfy.h>
export module cbot.tls.openssl;
import std;
import cbot.error;
import cbot.tls.config;

namespace cbot::tls {

struct ctx_free {
  void operator()(SSL_CTX* p) const noexcept { SSL_CTX_free(p); }
};
struct ssl_free {
  void operator()(SSL* p) const noexcept { SSL_free(p); }
};

std::string openssl_errors(std::string_view what) {
  std::string msg(what);
  while (auto e = ERR_get_error()) {
    char buf[256];
    ERR_error_string_n(e, buf, sizeof buf);
    msg += std::format(": {}", buf);
  }
  return msg;
}

}  // namespace cbot::tls

export namespace cbot::tls {

class openssl_engine {
 public:
  static constexpr std::string_view name = "openssl";

  openssl_engine(std::string_view host, const tls_config& cfg) {
    ctx_.reset(SSL_CTX_new(TLS_client_method()));
    if (!ctx_) throw tls_error(openssl_errors("SSL_CTX_new"));
    SSL_CTX_set_min_proto_version(ctx_.get(), TLS1_2_VERSION);
    SSL_CTX_set_verify(ctx_.get(), SSL_VERIFY_PEER, nullptr);
    auto ca = ca_file_of(cfg).string();
    if (ca.empty() || SSL_CTX_load_verify_file(ctx_.get(), ca.c_str()) != 1)
      throw tls_error(openssl_errors(std::format("load CA bundle '{}'", ca)));

    ssl_.reset(SSL_new(ctx_.get()));
    if (!ssl_) throw tls_error(openssl_errors("SSL_new"));
    std::string h(host);
    // SNI; SSL_set_tlsext_host_name is a macro with a C cast, so call what it expands to
    SSL_ctrl(ssl_.get(), SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name, const_cast<char*>(h.c_str()));
    if (SSL_set1_dnsname(ssl_.get(), h.c_str()) != 1)  // name check during verification (OpenSSL >= 4)
      throw tls_error(openssl_errors("SSL_set1_dnsname"));
    rbio_ = BIO_new(BIO_s_mem());
    wbio_ = BIO_new(BIO_s_mem());
    SSL_set_bio(ssl_.get(), rbio_, wbio_);  // SSL owns both BIOs now
    SSL_set_connect_state(ssl_.get());
  }

  bool handshake(std::string& in, std::string& out) {
    feed(in);
    int r = SSL_do_handshake(ssl_.get());
    drain(out);
    if (r == 1) return true;
    int e = SSL_get_error(ssl_.get(), r);
    if (e == SSL_ERROR_WANT_READ) return false;
    throw tls_error(failure("handshake"));
  }

  std::optional<std::size_t> decrypt(std::string& in, std::span<char> dst) {
    feed(in);
    int r = SSL_read(ssl_.get(), dst.data(), int(std::min<std::size_t>(dst.size(), INT_MAX)));
    drain(pending_);  // e.g. KeyUpdate replies; sent with the next write
    if (r > 0) return std::size_t(r);
    int e = SSL_get_error(ssl_.get(), r);
    if (e == SSL_ERROR_WANT_READ) return std::nullopt;
    if (e == SSL_ERROR_ZERO_RETURN) return 0;
    throw tls_error(failure("read"));
  }

  void encrypt(std::span<const char> src, std::string& out) {
    out += pending_;
    pending_.clear();
    while (!src.empty()) {
      int r = SSL_write(ssl_.get(), src.data(), int(std::min<std::size_t>(src.size(), INT_MAX)));
      if (r <= 0) throw tls_error(failure("write"));
      src = src.subspan(std::size_t(r));
    }
    drain(out);
  }

 private:
  void feed(std::string& in) {
    if (in.empty()) return;
    BIO_write(rbio_, in.data(), int(in.size()));  // memory BIO takes everything
    in.clear();
  }
  void drain(std::string& out) {
    char buf[16 * 1024];
    int n;
    while ((n = BIO_read(wbio_, buf, sizeof buf)) > 0) out.append(buf, std::size_t(n));
  }
  std::string failure(std::string_view what) {
    auto v = SSL_get_verify_result(ssl_.get());
    if (v != X509_V_OK)
      return std::format("openssl {}: certificate verification failed: {}", what,
                         X509_verify_cert_error_string(v));
    return openssl_errors(std::format("openssl {}", what));
  }

  std::unique_ptr<SSL_CTX, ctx_free> ctx_;
  std::unique_ptr<SSL, ssl_free> ssl_;
  BIO* rbio_ = nullptr;  // ownership: SSL_set_bio hands both BIOs to ssl_, which frees them
  BIO* wbio_ = nullptr;  // ownership: see rbio_
  std::string pending_;
};

}  // namespace cbot::tls
