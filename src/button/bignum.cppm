// Fixed-width unsigned numbers for button data (spec D.3): 512 bits hold the 459 bits that fit in
// 64 bytes of callback_data. Only what the codec needs: + and - of two numbers, * and / by a word.
export module cbot.button.bignum;
import std;

namespace cbot::detail {
__extension__ using u128 = unsigned __int128;  // GCC's 128-bit integer, for word products
}

export namespace cbot::detail {

class big {
 public:
  static constexpr std::size_t words = 8;

  constexpr big() = default;
  constexpr big(std::uint64_t v) noexcept { w_[0] = v; }  // NOLINT: implicit, as for any number

  constexpr bool is_zero() const noexcept {
    return std::ranges::all_of(w_, [](std::uint64_t x) { return x == 0; });
  }
  constexpr std::size_t bit_length() const noexcept {
    for (std::size_t i = words; i-- > 0;)
      if (w_[i]) return i * 64 + std::size_t(std::bit_width(w_[i]));
    return 0;
  }
  // The 64 bytes, lowest first.
  constexpr std::array<std::uint8_t, words * 8> bytes() const noexcept {
    std::array<std::uint8_t, words * 8> out{};
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = std::uint8_t(w_[i / 8] >> (8 * (i % 8)));
    return out;
  }
  // Lowercase hex without leading zeros ("0" for zero), and back (nullopt: not hex, too long).
  std::string to_hex() const {
    if (is_zero()) return "0";
    std::string out;
    for (std::size_t nib = (bit_length() + 3) / 4; nib-- > 0;)
      out += "0123456789abcdef"[(w_[nib / 16] >> (4 * (nib % 16))) & 0xF];
    return out;
  }
  static std::optional<big> from_hex(std::string_view s) {
    if (s.empty() || s.size() > words * 16) return std::nullopt;
    big r;
    for (char c : s) {
      int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
      if (v < 0) return std::nullopt;
      r = r.mul_add(16, std::uint64_t(v));
    }
    return r;
  }
  // The low word (the whole value when it is below 2^64).
  constexpr std::uint64_t low() const noexcept { return w_[0]; }

  // *this * m + a; std::length_error past 512 bits.
  constexpr big mul_add(std::uint64_t m, std::uint64_t a) const {
    big r;
    u128 carry = a;
    for (std::size_t i = 0; i < words; ++i) {
      u128 t = u128(w_[i]) * m + carry;
      r.w_[i] = std::uint64_t(t);
      carry = t >> 64;
    }
    if (carry) throw std::length_error("button data: number above 512 bits");
    return r;
  }
  // {*this / d, *this % d}; d > 0.
  constexpr std::pair<big, std::uint64_t> divmod(std::uint64_t d) const {
    if (d == 0) throw std::domain_error("big: division by zero");
    big q;
    u128 rem = 0;
    for (std::size_t i = words; i-- > 0;) {
      u128 cur = (rem << 64) | w_[i];
      q.w_[i] = std::uint64_t(cur / d);
      rem = cur % d;
    }
    return {q, std::uint64_t(rem)};
  }

  // Bit i (0 = lowest).
  constexpr bool bit(std::size_t i) const noexcept { return i < words * 64 && ((w_[i / 64] >> (i % 64)) & 1); }

  // *this * b; std::length_error past 512 bits.
  constexpr big mul(const big& b) const {
    if (b.fits_word()) return mul_add(b.w_[0], 0);
    if (fits_word()) return b.mul_add(w_[0], 0);
    big r;
    for (std::size_t i = 0; i < words; ++i) {
      if (!w_[i]) continue;
      u128 carry = 0;
      for (std::size_t j = 0; j < words; ++j) {
        if (i + j >= words) {
          if (b.w_[j] || carry) throw std::length_error("button data: number above 512 bits");
          continue;
        }
        u128 t = u128(w_[i]) * b.w_[j] + r.w_[i + j] + carry;
        r.w_[i + j] = std::uint64_t(t);
        carry = t >> 64;
      }
      if (carry) throw std::length_error("button data: number above 512 bits");
    }
    return r;
  }
  // {*this / d, *this % d}; d > 0. Binary long division unless d fits in a word.
  constexpr std::pair<big, big> divmod(const big& d) const {
    if (d.fits_word()) {
      auto [q, r] = divmod(d.w_[0]);
      return {q, big(r)};
    }
    big q, r;
    for (std::size_t i = bit_length(); i-- > 0;) {
      r = r.mul_add(2, bit(i) ? 1 : 0);
      if (!(r < d)) {
        r = r - d;
        q.w_[i / 64] |= std::uint64_t(1) << (i % 64);
      }
    }
    return {q, r};
  }
  constexpr bool fits_word() const noexcept {
    return std::ranges::all_of(w_ | std::views::drop(1), [](std::uint64_t x) { return x == 0; });
  }

  friend constexpr big operator+(const big& a, const big& b) {
    big r;
    u128 carry = 0;
    for (std::size_t i = 0; i < words; ++i) {
      u128 t = u128(a.w_[i]) + b.w_[i] + carry;
      r.w_[i] = std::uint64_t(t);
      carry = t >> 64;
    }
    if (carry) throw std::length_error("button data: number above 512 bits");
    return r;
  }
  // a - b; a >= b.
  friend constexpr big operator-(const big& a, const big& b) {
    if (a < b) throw std::domain_error("big: negative result");
    big r;
    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < words; ++i) {
      std::uint64_t x = a.w_[i], y = b.w_[i];
      std::uint64_t d = x - y - borrow;
      borrow = (x < y || (x == y && borrow)) ? 1 : 0;
      r.w_[i] = d;
    }
    return r;
  }
  friend constexpr std::strong_ordering operator<=>(const big& a, const big& b) noexcept {
    for (std::size_t i = words; i-- > 0;)
      if (a.w_[i] != b.w_[i]) return a.w_[i] <=> b.w_[i];
    return std::strong_ordering::equal;
  }
  // written out: a defaulted friend operator== in a module interface crashes GCC 16.2 in importers
  friend constexpr bool operator==(const big& a, const big& b) noexcept { return a.w_ == b.w_; }

 private:
  std::array<std::uint64_t, words> w_{};
};

}  // namespace cbot::detail
