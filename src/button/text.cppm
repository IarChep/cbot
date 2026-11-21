// A number <-> callback_data text (spec D.3, step 5): enumerative coding of the strings of 1..64
// bytes over an alphabet. For utf8 the strings are all valid UTF-8 (no surrogates, no overlongs):
// 459 bits in 64 bytes, against 384 for base64. Every number below capacity() has exactly one text,
// the shortest one comes first, and every text decodes to one number or is rejected.
export module cbot.button.text;
import std;
export import cbot.button.bignum;

export namespace cbot {

// What callback_data is made of: any valid UTF-8 (459 bits), ASCII codes 0..127 (448 bits) or
// printable ASCII 0x20..0x7E (420 bits, readable in logs).
enum class alphabet { utf8, ascii, printable };

}  // namespace cbot

namespace cbot::button_text::detail {

using cbot::detail::big;

inline constexpr std::size_t max_bytes = 64;

struct char_class {
  std::size_t len;      // bytes per character
  std::uint32_t count;  // characters in the class
};
inline constexpr std::array<char_class, 4> utf8_classes{{{1, 128}, {2, 1920}, {3, 61440}, {4, 1048576}}};
inline constexpr std::array<char_class, 1> ascii_classes{{{1, 128}}};
inline constexpr std::array<char_class, 1> printable_classes{{{1, 95}}};

constexpr std::span<const char_class> classes_of(alphabet a) {
  switch (a) {
    case alphabet::utf8: return utf8_classes;
    case alphabet::ascii: return ascii_classes;
    case alphabet::printable: return printable_classes;
  }
  return {};
}

// counts[n]: strings of exactly n bytes, n = 0..64 (counts[0] = 1, the empty rest).
constexpr std::array<big, max_bytes + 1> make_counts(alphabet a) {
  std::array<big, max_bytes + 1> c{};
  c[0] = big(1);
  for (std::size_t n = 1; n <= max_bytes; ++n)
    for (auto cl : classes_of(a))
      if (cl.len <= n) c[n] = c[n] + c[n - cl.len].mul_add(cl.count, 0);
  return c;
}
inline constexpr auto utf8_counts = make_counts(alphabet::utf8);
inline constexpr auto ascii_counts = make_counts(alphabet::ascii);
inline constexpr auto printable_counts = make_counts(alphabet::printable);

constexpr const std::array<big, max_bytes + 1>& counts(alphabet a) {
  switch (a) {
    case alphabet::ascii: return ascii_counts;
    case alphabet::printable: return printable_counts;
    default: return utf8_counts;
  }
}

constexpr big capacity_of(alphabet a) {
  big sum;
  for (std::size_t n = 1; n <= max_bytes; ++n) sum = sum + counts(a)[n];
  return sum;
}

void put_utf8(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) {
    out += char(cp);
  } else if (cp < 0x800) {
    out += char(0xC0 | (cp >> 6));
    out += char(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += char(0xE0 | (cp >> 12));
    out += char(0x80 | ((cp >> 6) & 0x3F));
    out += char(0x80 | (cp & 0x3F));
  } else {
    out += char(0xF0 | (cp >> 18));
    out += char(0x80 | ((cp >> 12) & 0x3F));
    out += char(0x80 | ((cp >> 6) & 0x3F));
    out += char(0x80 | (cp & 0x3F));
  }
}

void put_char(std::string& out, alphabet a, std::size_t cls, std::uint32_t idx) {
  switch (a) {
    case alphabet::printable: out += char(0x20 + idx); return;
    case alphabet::ascii: out += char(idx); return;
    case alphabet::utf8: break;
  }
  switch (cls) {
    case 0: out += char(idx); return;
    case 1: put_utf8(out, 0x80 + idx); return;
    case 2: {
      std::uint32_t cp = 0x800 + idx;
      if (cp >= 0xD800) cp += 0x800;  // past the surrogates
      put_utf8(out, cp);
      return;
    }
    default: put_utf8(out, 0x10000 + idx); return;
  }
}

struct read_char {
  std::size_t cls;
  std::uint32_t idx;
  std::size_t len;
};

constexpr bool cont(unsigned char b) { return (b & 0xC0) == 0x80; }

// The character at the front of `s`, strictly checked; nullopt if it is not in the alphabet.
std::optional<read_char> get_char(std::string_view s, alphabet a) {
  auto b0 = static_cast<unsigned char>(s[0]);
  if (a == alphabet::printable) {
    if (b0 < 0x20 || b0 > 0x7E) return std::nullopt;
    return read_char{0, std::uint32_t(b0 - 0x20), 1};
  }
  if (b0 < 0x80) return read_char{0, b0, 1};
  if (a == alphabet::ascii) return std::nullopt;
  auto at = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
  if (b0 >= 0xC2 && b0 <= 0xDF) {
    if (s.size() < 2 || !cont(at(1))) return std::nullopt;
    std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (at(1) & 0x3Fu);
    return read_char{1, cp - 0x80, 2};
  }
  if (b0 >= 0xE0 && b0 <= 0xEF) {
    if (s.size() < 3 || !cont(at(1)) || !cont(at(2))) return std::nullopt;
    std::uint32_t cp = ((b0 & 0x0Fu) << 12) | ((at(1) & 0x3Fu) << 6) | (at(2) & 0x3Fu);
    if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return std::nullopt;  // overlong, surrogate
    return read_char{2, cp - 0x800 - (cp >= 0xE000 ? 0x800 : 0), 3};
  }
  if (b0 >= 0xF0 && b0 <= 0xF4) {
    if (s.size() < 4 || !cont(at(1)) || !cont(at(2)) || !cont(at(3))) return std::nullopt;
    std::uint32_t cp = ((b0 & 0x07u) << 18) | ((at(1) & 0x3Fu) << 12) | ((at(2) & 0x3Fu) << 6) | (at(3) & 0x3Fu);
    if (cp < 0x10000 || cp > 0x10FFFF) return std::nullopt;  // overlong, out of Unicode
    return read_char{3, cp - 0x10000, 4};
  }
  return std::nullopt;  // continuation byte, C0/C1 (overlong), F5..FF
}

}  // namespace cbot::button_text::detail

export namespace cbot::button_text {

// How many numbers fit: texts of 1..64 bytes over `a`.
cbot::detail::big capacity(alphabet a) {
  static const std::array<cbot::detail::big, 3> caps{detail::capacity_of(alphabet::utf8),
                                                      detail::capacity_of(alphabet::ascii),
                                                      detail::capacity_of(alphabet::printable)};
  return caps[std::size_t(a)];
}

// Texts of exactly n bytes (n <= 64).
cbot::detail::big count(alphabet a, std::size_t n) { return detail::counts(a).at(n); }

// The text of number n (shortest texts first); std::length_error if n >= capacity(a).
std::string encode(cbot::detail::big n, alphabet a) {
  using cbot::detail::big;
  auto& c = detail::counts(a);
  std::size_t len = 1;
  for (; len <= detail::max_bytes && !(n < c[len]); ++len) n = n - c[len];
  if (len > detail::max_bytes) throw std::length_error("button data does not fit in 64 bytes of callback_data");
  std::string out;
  out.reserve(len);
  for (std::size_t k = len; k > 0;) {  // k: bytes left to fill
    auto cls = detail::classes_of(a);
    for (std::size_t ci = 0; ci < cls.size(); ++ci) {
      if (cls[ci].len > k) break;
      const big& block = c[k - cls[ci].len];  // rests after a character of this class
      big all = block.mul_add(cls[ci].count, 0);
      if (!(n < all)) {
        n = n - all;
        continue;
      }
      std::uint32_t lo = 0, hi = cls[ci].count;  // the largest idx with block * idx <= n
      while (hi - lo > 1) {
        std::uint32_t mid = lo + (hi - lo) / 2;
        if (block.mul_add(mid, 0) <= n)
          lo = mid;
        else
          hi = mid;
      }
      n = n - block.mul_add(lo, 0);
      detail::put_char(out, a, ci, lo);
      k -= cls[ci].len;
      break;
    }
  }
  return out;
}

// The number of `s`, or nullopt: empty, longer than 64 bytes, or not a text over `a` (invalid or
// overlong UTF-8, surrogates, bytes outside the alphabet).
std::optional<cbot::detail::big> decode(std::string_view s, alphabet a) {
  using cbot::detail::big;
  if (s.empty() || s.size() > detail::max_bytes) return std::nullopt;
  auto& c = detail::counts(a);
  auto cls = detail::classes_of(a);
  big n;
  for (std::size_t len = 1; len < s.size(); ++len) n = n + c[len];
  for (std::size_t pos = 0; pos < s.size();) {
    auto ch = detail::get_char(s.substr(pos), a);
    if (!ch) return std::nullopt;
    std::size_t k = s.size() - pos;
    for (std::size_t ci = 0; ci < ch->cls; ++ci) n = n + c[k - cls[ci].len].mul_add(cls[ci].count, 0);
    n = n + c[k - ch->len].mul_add(ch->idx, 0);
    pos += ch->len;
  }
  return n;
}

}  // namespace cbot::button_text
