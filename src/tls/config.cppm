export module cbot.tls.config;
import std;

export namespace cbot::tls {

struct tls_config {
  // CA bundle for OpenSSL/mbedTLS/wolfSSL; empty = default_ca_file(). SChannel uses the Windows store.
  std::filesystem::path ca_file;
};

// Bundle found at configure time (MSYS2 or distro location).
inline std::filesystem::path default_ca_file() { return CBOT_DEFAULT_CA_FILE; }

inline std::filesystem::path ca_file_of(const tls_config& c) {
  return c.ca_file.empty() ? default_ca_file() : c.ca_file;
}

// A TLS client engine works purely on memory buffers, so one socket layer serves every backend.
//  handshake: consumes ciphertext from `in`, appends records to send to `out`; true = finished.
//  decrypt:   plaintext into `dst`; nullopt = need more ciphertext; 0 = peer closed (close_notify).
//  encrypt:   appends records for `src` to `out`.
// Certificate chain and host name verification are mandatory in every engine.
template <class E>
concept tls_engine =
    std::constructible_from<E, std::string_view, const tls_config&> &&
    requires(E& e, std::string& in, std::string& out, std::span<char> dst, std::span<const char> src) {
      { e.handshake(in, out) } -> std::same_as<bool>;
      { e.decrypt(in, dst) } -> std::same_as<std::optional<std::size_t>>;
      { e.encrypt(src, out) } -> std::same_as<void>;
      { E::name } -> std::convertible_to<std::string_view>;
    };

}  // namespace cbot::tls
