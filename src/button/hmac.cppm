// SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104), for signed buttons (spec D.6): one portable
// implementation instead of a wrapper per TLS backend. Checked against FIPS 180-4 and RFC 4231
// vectors in test_button.
export module cbot.button.hmac;
import std;

namespace cbot::hmac::detail {

inline constexpr std::array<std::uint32_t, 64> k{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

class sha256_state {
 public:
  void update(std::span<const std::uint8_t> data) {
    for (auto b : data) {
      block_[used_++] = b;
      if (used_ == 64) {
        compress();
        used_ = 0;
      }
    }
    bits_ += std::uint64_t(data.size()) * 8;
  }
  std::array<std::uint8_t, 32> finish() {
    std::uint64_t bits = bits_;
    std::uint8_t one = 0x80;
    update({&one, 1});
    std::uint8_t zero = 0;
    while (used_ != 56) update({&zero, 1});
    std::array<std::uint8_t, 8> len{};
    for (int i = 0; i < 8; ++i) len[std::size_t(i)] = std::uint8_t(bits >> (56 - 8 * i));
    update(len);
    std::array<std::uint8_t, 32> out{};
    for (std::size_t i = 0; i < 8; ++i)
      for (std::size_t j = 0; j < 4; ++j) out[i * 4 + j] = std::uint8_t(h_[i] >> (24 - 8 * j));
    return out;
  }

 private:
  void compress() {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i)
      w[i] = std::uint32_t(block_[4 * i]) << 24 | std::uint32_t(block_[4 * i + 1]) << 16 |
             std::uint32_t(block_[4 * i + 2]) << 8 | block_[4 * i + 3];
    for (std::size_t i = 16; i < 64; ++i) {
      auto s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      auto s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = h_;
    for (std::size_t i = 0; i < 64; ++i) {
      auto s1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
      auto ch = (e & f) ^ (~e & g);
      auto t1 = h + s1 + ch + k[i] + w[i];
      auto s0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
      auto maj = (a & b) ^ (a & c) ^ (b & c);
      auto t2 = s0 + maj;
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    std::array<std::uint32_t, 8> add{a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < 8; ++i) h_[i] += add[i];
  }

  std::array<std::uint32_t, 8> h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::array<std::uint8_t, 64> block_{};
  std::size_t used_ = 0;
  std::uint64_t bits_ = 0;
};

}  // namespace cbot::hmac::detail

export namespace cbot::hmac {

inline std::array<std::uint8_t, 32> sha256(std::span<const std::uint8_t> data) {
  detail::sha256_state s;
  s.update(data);
  return s.finish();
}

inline std::array<std::uint8_t, 32> hmac_sha256(std::span<const std::uint8_t> key, std::span<const std::uint8_t> msg) {
  std::array<std::uint8_t, 64> k{};
  if (key.size() > 64) {
    auto h = sha256(key);
    std::ranges::copy(h, k.begin());
  } else {
    std::ranges::copy(key, k.begin());
  }
  std::array<std::uint8_t, 64> pad{};
  detail::sha256_state inner;
  for (std::size_t i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x36;
  inner.update(pad);
  inner.update(msg);
  auto ih = inner.finish();
  detail::sha256_state outer;
  for (std::size_t i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x5c;
  outer.update(pad);
  outer.update(ih);
  return outer.finish();
}

}  // namespace cbot::hmac
