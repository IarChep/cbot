module;
#include "../core/win/win32.h"
#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>
#include <sspi.h>
export module cbot.tls.schannel;
import std;
import cbot.error;
import cbot.tls.config;

namespace cbot::tls {

std::string sspi_error(const char* what, SECURITY_STATUS s) {
  std::string_view name;
  switch (s) {
    case SEC_E_WRONG_PRINCIPAL: name = "certificate name mismatch"; break;
    case SEC_E_CERT_EXPIRED: name = "certificate expired"; break;
    case SEC_E_UNTRUSTED_ROOT: name = "untrusted root certificate"; break;
    case CERT_E_CN_NO_MATCH: name = "certificate name mismatch"; break;
    case SEC_E_ILLEGAL_MESSAGE: name = "illegal message"; break;
    case SEC_E_ALGORITHM_MISMATCH: name = "no common algorithm"; break;
    default: name = "error"; break;
  }
  return std::format("schannel {}: {} (0x{:08x})", what, name, static_cast<std::uint32_t>(s));
}

}  // namespace cbot::tls

export namespace cbot::tls {

// shortcut: TLS 1.2 only (SCHANNEL_CRED); TLS 1.3 needs SCH_CREDENTIALS plus post-handshake
// message handling in decrypt — add both together if 1.3 is required
class schannel_engine {
 public:
  static constexpr std::string_view name = "schannel";

  schannel_engine(std::string_view host, const tls_config&) : host_(host.begin(), host.end()) {
    SCHANNEL_CRED sc{};
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
    // AUTO_CRED_VALIDATION: Schannel itself checks the chain and the target name
    sc.dwFlags = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO;
    TimeStamp expiry;
    auto s = AcquireCredentialsHandleW(nullptr, const_cast<wchar_t*>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND,
                                       nullptr, &sc, nullptr, nullptr, &cred_, &expiry);
    if (s != SEC_E_OK) throw tls_error(sspi_error("AcquireCredentialsHandle", s));
  }
  ~schannel_engine() {
    if (have_ctx_) DeleteSecurityContext(&ctx_);
    FreeCredentialsHandle(&cred_);
  }
  schannel_engine(const schannel_engine&) = delete;
  schannel_engine& operator=(const schannel_engine&) = delete;

  bool handshake(std::string& in, std::string& out) {
    constexpr DWORD flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                            ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;
    for (;;) {
      SecBuffer out_buf{0, SECBUFFER_TOKEN, nullptr};
      SecBufferDesc out_desc{SECBUFFER_VERSION, 1, &out_buf};
      DWORD attrs = 0;
      SECURITY_STATUS s;
      SecBuffer in_bufs[2]{};
      if (!have_ctx_) {
        s = InitializeSecurityContextW(&cred_, nullptr, host_.data(), flags, 0, 0, nullptr, 0, &ctx_,
                                       &out_desc, &attrs, nullptr);
        have_ctx_ = true;
      } else {
        if (in.empty()) return false;
        in_bufs[0] = {ULONG(in.size()), SECBUFFER_TOKEN, in.data()};
        in_bufs[1] = {0, SECBUFFER_EMPTY, nullptr};
        SecBufferDesc in_desc{SECBUFFER_VERSION, 2, in_bufs};
        s = InitializeSecurityContextW(&cred_, &ctx_, host_.data(), flags, 0, 0, &in_desc, 0, nullptr,
                                       &out_desc, &attrs, nullptr);
      }
      if (s == SEC_E_INCOMPLETE_MESSAGE) return false;
      if (out_buf.pvBuffer) {
        if (out_buf.cbBuffer) out.append(static_cast<char*>(out_buf.pvBuffer), out_buf.cbBuffer);
        FreeContextBuffer(out_buf.pvBuffer);
      }
      if (s != SEC_E_OK && s != SEC_I_CONTINUE_NEEDED) throw tls_error(sspi_error("handshake", s));
      // keep only the bytes Schannel did not consume
      if (in_bufs[1].BufferType == SECBUFFER_EXTRA)
        in.erase(0, in.size() - in_bufs[1].cbBuffer);
      else if (in_bufs[0].BufferType != 0)
        in.clear();
      if (s == SEC_E_OK) {
        if (auto q = QueryContextAttributesW(&ctx_, SECPKG_ATTR_STREAM_SIZES, &sizes_); q != SEC_E_OK)
          throw tls_error(sspi_error("QueryContextAttributes", q));
        return true;
      }
      if (in.empty()) return false;  // CONTINUE_NEEDED: wait for the peer, else process what's left
    }
  }

  std::optional<std::size_t> decrypt(std::string& in, std::span<char> dst) {
    for (;;) {
      if (!plain_.empty()) {
        auto n = std::min(plain_.size(), dst.size());
        std::memcpy(dst.data(), plain_.data(), n);
        plain_.erase(0, n);
        return n;
      }
      if (closed_) return 0;
      if (in.empty()) return std::nullopt;

      SecBuffer bufs[4]{{ULONG(in.size()), SECBUFFER_DATA, in.data()},
                        {0, SECBUFFER_EMPTY, nullptr},
                        {0, SECBUFFER_EMPTY, nullptr},
                        {0, SECBUFFER_EMPTY, nullptr}};
      SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};
      auto s = DecryptMessage(&ctx_, &desc, 0, nullptr);
      if (s == SEC_E_INCOMPLETE_MESSAGE) return std::nullopt;
      if (s == SEC_I_CONTEXT_EXPIRED) {
        closed_ = true;
        in.clear();
        return 0;
      }
      if (s == SEC_I_RENEGOTIATE) throw tls_error("schannel: renegotiation is not supported");
      if (s != SEC_E_OK) throw tls_error(sspi_error("decrypt", s));
      std::size_t extra = 0;
      for (auto& b : bufs) {
        if (b.BufferType == SECBUFFER_DATA && b.cbBuffer)
          plain_.append(static_cast<char*>(b.pvBuffer), b.cbBuffer);  // decrypted in place: copy first
        if (b.BufferType == SECBUFFER_EXTRA) extra = b.cbBuffer;
      }
      in.erase(0, in.size() - extra);
    }
  }

  void encrypt(std::span<const char> src, std::string& out) {
    while (!src.empty()) {
      auto n = std::min<std::size_t>(src.size(), sizes_.cbMaximumMessage);
      std::string rec(sizes_.cbHeader + n + sizes_.cbTrailer, '\0');
      std::memcpy(rec.data() + sizes_.cbHeader, src.data(), n);
      SecBuffer bufs[4]{{sizes_.cbHeader, SECBUFFER_STREAM_HEADER, rec.data()},
                        {ULONG(n), SECBUFFER_DATA, rec.data() + sizes_.cbHeader},
                        {sizes_.cbTrailer, SECBUFFER_STREAM_TRAILER, rec.data() + sizes_.cbHeader + n},
                        {0, SECBUFFER_EMPTY, nullptr}};
      SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};
      if (auto s = EncryptMessage(&ctx_, 0, &desc, 0); s != SEC_E_OK) throw tls_error(sspi_error("encrypt", s));
      out.append(rec.data(), bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer);
      src = src.subspan(n);
    }
  }

 private:
  std::wstring host_;
  CredHandle cred_{};
  CtxtHandle ctx_{};
  bool have_ctx_ = false;
  bool closed_ = false;
  SecPkgContext_StreamSizes sizes_{};
  std::string plain_;  // decrypted but not yet handed out
};

}  // namespace cbot::tls
