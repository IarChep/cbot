module;
#ifdef _WIN32
#include "../core/win/win32.h"
#endif
#include <wolfssl/options.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfio.h>
export module cbot.tls.wolfssl;
import std;
import cbot.error;
import cbot.tls.config;

namespace cbot::tls {

struct wctx_free {
  void operator()(WOLFSSL_CTX* p) const noexcept { wolfSSL_CTX_free(p); }
};
struct wssl_free {
  void operator()(WOLFSSL* p) const noexcept { wolfSSL_free(p); }
};

}  // namespace cbot::tls

export namespace cbot::tls {

class wolfssl_engine {
 public:
  static constexpr std::string_view name = "wolfssl";

  wolfssl_engine(std::string_view host, const tls_config& cfg) {
    static std::once_flag init_once;
    std::call_once(init_once, [] { wolfSSL_Init(); });
    ctx_.reset(wolfSSL_CTX_new(wolfTLS_client_method()));
    if (!ctx_) throw tls_error("wolfssl: CTX_new failed");
    wolfSSL_CTX_set_verify(ctx_.get(), WOLFSSL_VERIFY_PEER, nullptr);
    auto ca = ca_file_of(cfg).string();
    // IGNORE_ERR: a bundle may contain certs this build cannot parse; the rest still load
    if (ca.empty() || wolfSSL_CTX_load_verify_locations_ex(ctx_.get(), ca.c_str(), nullptr,
                                                           WOLFSSL_LOAD_FLAG_IGNORE_ERR) != WOLFSSL_SUCCESS)
      throw tls_error(std::format("wolfssl: cannot load CA bundle '{}'", ca));
    wolfSSL_CTX_SetIORecv(ctx_.get(), &recv_cb);
    wolfSSL_CTX_SetIOSend(ctx_.get(), &send_cb);

    ssl_.reset(wolfSSL_new(ctx_.get()));
    if (!ssl_) throw tls_error("wolfssl: new failed");
    std::string h(host);
    if (wolfSSL_UseSNI(ssl_.get(), WOLFSSL_SNI_HOST_NAME, h.data(), static_cast<unsigned short>(h.size())) !=
            WOLFSSL_SUCCESS ||
        wolfSSL_check_domain_name(ssl_.get(), h.c_str()) != WOLFSSL_SUCCESS)
      throw tls_error("wolfssl: SNI / domain check setup failed");
    wolfSSL_SetIOReadCtx(ssl_.get(), this);
    wolfSSL_SetIOWriteCtx(ssl_.get(), this);
  }

  bool handshake(std::string& in, std::string& out) {
    in_ = &in;
    out_ = &out;
    int r = wolfSSL_connect(ssl_.get());
    if (r == WOLFSSL_SUCCESS) return true;
    int e = wolfSSL_get_error(ssl_.get(), r);
    if (e == WOLFSSL_ERROR_WANT_READ || e == WOLFSSL_ERROR_WANT_WRITE) return false;
    throw tls_error(error_text("handshake", e));
  }

  std::optional<std::size_t> decrypt(std::string& in, std::span<char> dst) {
    in_ = &in;
    out_ = &pending_;
    int r = wolfSSL_read(ssl_.get(), dst.data(), int(std::min<std::size_t>(dst.size(), INT_MAX)));
    if (r > 0) return std::size_t(r);
    int e = wolfSSL_get_error(ssl_.get(), r);
    if (e == WOLFSSL_ERROR_WANT_READ || e == WOLFSSL_ERROR_WANT_WRITE) return std::nullopt;
    if (e == WOLFSSL_ERROR_ZERO_RETURN) return 0;
    throw tls_error(error_text("read", e));
  }

  void encrypt(std::span<const char> src, std::string& out) {
    out += pending_;
    pending_.clear();
    out_ = &out;
    while (!src.empty()) {
      int r = wolfSSL_write(ssl_.get(), src.data(), int(std::min<std::size_t>(src.size(), INT_MAX)));
      if (r <= 0) throw tls_error(error_text("write", wolfSSL_get_error(ssl_.get(), r)));
      src = src.subspan(std::size_t(r));
    }
  }

 private:
  static int recv_cb(WOLFSSL*, char* buf, int sz, void* self) {
    auto& in = *static_cast<wolfssl_engine*>(self)->in_;
    if (in.empty()) return WOLFSSL_CBIO_ERR_WANT_READ;
    auto n = std::min<std::size_t>(std::size_t(sz), in.size());
    std::memcpy(buf, in.data(), n);
    in.erase(0, n);
    return int(n);
  }
  static int send_cb(WOLFSSL*, char* buf, int sz, void* self) {
    static_cast<wolfssl_engine*>(self)->out_->append(buf, std::size_t(sz));
    return sz;
  }
  static std::string error_text(std::string_view what, int e) {
    char buf[WOLFSSL_MAX_ERROR_SZ];
    wolfSSL_ERR_error_string_n(static_cast<unsigned long>(e), buf, sizeof buf);
    return std::format("wolfssl {}: {} ({})", what, buf, e);
  }

  std::unique_ptr<WOLFSSL_CTX, wctx_free> ctx_;
  std::unique_ptr<WOLFSSL, wssl_free> ssl_;
  std::string* in_ = nullptr;
  std::string* out_ = nullptr;
  std::string pending_;
};

}  // namespace cbot::tls
