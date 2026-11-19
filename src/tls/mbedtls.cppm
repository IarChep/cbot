module;
#ifdef _WIN32
#include "../core/win/win32.h"
#endif
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/error.h>
#include <psa/crypto.h>
export module cbot.tls.mbedtls;
import std;
import cbot.error;
import cbot.tls.config;

namespace cbot::tls {

std::string mbed_error(std::string_view what, int code) {
  char buf[256];
  mbedtls_strerror(code, buf, sizeof buf);
  return std::format("mbedtls {}: {} (-0x{:04x})", what, buf, -code);
}

}  // namespace cbot::tls

export namespace cbot::tls {

class mbedtls_engine {
 public:
  static constexpr std::string_view name = "mbedtls";

  mbedtls_engine(std::string_view host, const tls_config& cfg) {
    static std::once_flag psa_once;
    std::call_once(psa_once, [] {
      if (psa_crypto_init() != PSA_SUCCESS) throw tls_error("mbedtls: psa_crypto_init failed");
    });
    mbedtls_ssl_init(&ssl_);
    mbedtls_ssl_config_init(&conf_);
    mbedtls_x509_crt_init(&ca_);
    mbedtls_entropy_init(&entropy_);
    mbedtls_ctr_drbg_init(&drbg_);

    if (int r = mbedtls_ctr_drbg_seed(&drbg_, mbedtls_entropy_func, &entropy_, nullptr, 0))
      throw tls_error(mbed_error("ctr_drbg_seed", r));
    auto ca = ca_file_of(cfg).string();
    if (ca.empty() || mbedtls_x509_crt_parse_file(&ca_, ca.c_str()) < 0)  // >0: some certs skipped, fine
      throw tls_error(std::format("mbedtls: cannot load CA bundle '{}'", ca));
    if (int r = mbedtls_ssl_config_defaults(&conf_, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                            MBEDTLS_SSL_PRESET_DEFAULT))
      throw tls_error(mbed_error("config_defaults", r));
    mbedtls_ssl_conf_authmode(&conf_, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf_, &ca_, nullptr);
    mbedtls_ssl_conf_rng(&conf_, mbedtls_ctr_drbg_random, &drbg_);
    if (int r = mbedtls_ssl_setup(&ssl_, &conf_)) throw tls_error(mbed_error("ssl_setup", r));
    std::string h(host);
    if (int r = mbedtls_ssl_set_hostname(&ssl_, h.c_str()))  // SNI + certificate name check
      throw tls_error(mbed_error("set_hostname", r));
    mbedtls_ssl_set_bio(&ssl_, this, &send_cb, &recv_cb, nullptr);
  }
  ~mbedtls_engine() {
    mbedtls_ssl_free(&ssl_);
    mbedtls_ssl_config_free(&conf_);
    mbedtls_x509_crt_free(&ca_);
    mbedtls_ctr_drbg_free(&drbg_);
    mbedtls_entropy_free(&entropy_);
  }
  mbedtls_engine(const mbedtls_engine&) = delete;
  mbedtls_engine& operator=(const mbedtls_engine&) = delete;

  bool handshake(std::string& in, std::string& out) {
    in_ = &in;
    out_ = &out;
    int r = mbedtls_ssl_handshake(&ssl_);
    if (r == 0) return true;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return false;
    if (auto flags = mbedtls_ssl_get_verify_result(&ssl_); flags != 0 && flags != std::uint32_t(-1)) {
      char info[512];
      mbedtls_x509_crt_verify_info(info, sizeof info, "", flags);
      throw tls_error(std::format("mbedtls handshake: certificate verification failed: {}", info));
    }
    throw tls_error(mbed_error("handshake", r));
  }

  std::optional<std::size_t> decrypt(std::string& in, std::span<char> dst) {
    in_ = &in;
    out_ = &pending_;
    for (;;) {
      int r = mbedtls_ssl_read(&ssl_, reinterpret_cast<unsigned char*>(dst.data()), dst.size());
      if (r > 0) return std::size_t(r);
      if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
      if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return std::nullopt;
      if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;  // TLS 1.3 ticket, not data
      throw tls_error(mbed_error("read", r));
    }
  }

  void encrypt(std::span<const char> src, std::string& out) {
    out += pending_;
    pending_.clear();
    out_ = &out;
    while (!src.empty()) {
      int r = mbedtls_ssl_write(&ssl_, reinterpret_cast<const unsigned char*>(src.data()), src.size());
      if (r < 0) throw tls_error(mbed_error("write", r));
      src = src.subspan(std::size_t(r));
    }
  }

 private:
  static int send_cb(void* self, const unsigned char* buf, std::size_t len) {
    static_cast<mbedtls_engine*>(self)->out_->append(reinterpret_cast<const char*>(buf), len);
    return int(len);
  }
  static int recv_cb(void* self, unsigned char* buf, std::size_t len) {
    auto& in = *static_cast<mbedtls_engine*>(self)->in_;
    if (in.empty()) return MBEDTLS_ERR_SSL_WANT_READ;
    auto n = std::min(len, in.size());
    std::memcpy(buf, in.data(), n);
    in.erase(0, n);
    return int(n);
  }

  mbedtls_ssl_context ssl_;
  mbedtls_ssl_config conf_;
  mbedtls_x509_crt ca_;
  mbedtls_entropy_context entropy_;
  mbedtls_ctr_drbg_context drbg_;
  std::string* in_ = nullptr;
  std::string* out_ = nullptr;
  std::string pending_;
};

}  // namespace cbot::tls
