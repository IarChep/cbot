// Button data schema from the type (spec D.2-D.3), by reflection over an aggregate:
// - the bounded part is one mixed-radix number: bool (2), enum (its enumerators), an integer with
//   [[=cbot::range(lo, hi)]] (hi - lo + 1), optional<X> (D(X) + 1), array<X, N> and nested
//   aggregates (the product), variant<A...> (the sum), the length of a [[=cbot::max_len(n)]]
//   std::string (n + 1); no fractional bit is lost per field;
// - the tail is a bit stream: integers without a range (zigzag, then Elias-delta, so small values
//   are short) and the bytes of strings (8 bits each); as a number it has a leading 1.
// pack() gives M = V + D * U (V the bounded part, D its domain, U the tail; no U for a type without
// a tail), unpack() reverses it and rejects anything that is not a value of the type.
export module cbot.button.schema;
import std;
export import cbot.button.bignum;
export import cbot.button.annotations;

namespace cbot::button_schema::detail {

using cbot::detail::big;

template <class T> inline constexpr bool is_optional = false;
template <class T> inline constexpr bool is_optional<std::optional<T>> = true;
template <class T> inline constexpr bool is_array = false;
template <class T, std::size_t N> inline constexpr bool is_array<std::array<T, N>> = true;
template <class T> inline constexpr bool is_variant = false;
template <class... A> inline constexpr bool is_variant<std::variant<A...>> = true;
template <class T> inline constexpr bool is_span = false;
template <class T, std::size_t E> inline constexpr bool is_span<std::span<T, E>> = true;

consteval std::optional<cbot::range> range_of(std::meta::info f) {
  if (f == ^^void) return std::nullopt;
  auto a = std::meta::annotations_of_with_type(f, ^^cbot::range);
  if (a.empty()) return std::nullopt;
  return std::meta::extract<cbot::range>(a[0]);
}
consteval std::optional<std::size_t> max_len_of(std::meta::info f) {
  if (f == ^^void) return std::nullopt;
  auto a = std::meta::annotations_of_with_type(f, ^^cbot::max_len);
  if (a.empty()) return std::nullopt;
  return std::meta::extract<cbot::max_len>(a[0]).n;
}

// std::to_string is not constexpr in libstdc++ 16.
consteval std::string num(std::int64_t v) {
  if (v == 0) return "0";
  bool neg = v < 0;
  std::uint64_t u = neg ? std::uint64_t(0) - std::uint64_t(v) : std::uint64_t(v);
  std::string s;
  for (; u; u /= 10) s.insert(s.begin(), char('0' + u % 10));
  return neg ? "-" + s : s;
}

template <class T>
consteval auto fields() {
  return std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()));
}

// ---- errors -------------------------------------------------------------------------------------

template <class T, std::meta::info F>
consteval std::string error_of(std::string path) {
  using U = std::remove_cv_t<T>;
  auto here = [&](std::string what) { return (path.empty() ? std::string("the type") : path) + ": " + what; };
  auto type = [] { return std::string(std::meta::display_string_of(^^U)); };
  if constexpr (std::is_reference_v<U> || std::is_pointer_v<U> || std::is_member_pointer_v<U>) {
    return here(type() + " is a pointer or reference: button data must own its values");
  } else if constexpr (std::is_floating_point_v<U>) {
    return here("floating point is not supported (use an integer with a scale)");
  } else if constexpr (std::same_as<U, bool>) {
    return "";
  } else if constexpr (std::is_enum_v<U>) {
    return std::meta::enumerators_of(^^U).empty() ? here("an enum without enumerators") : "";
  } else if constexpr (std::integral<U>) {
    constexpr auto r = range_of(F);
    if constexpr (r.has_value()) {
      if (r->lo > r->hi) return here("range(lo, hi) needs lo <= hi");
      if (!std::in_range<U>(r->lo) || !std::in_range<U>(r->hi)) return here("range does not fit " + type());
    }
    return "";
  } else if constexpr (is_optional<U>) {
    return error_of<typename U::value_type, F>(path);
  } else if constexpr (is_array<U>) {
    return error_of<typename U::value_type, F>(path);
  } else if constexpr (is_variant<U>) {
    std::string e;
    [&]<std::size_t... I>(std::index_sequence<I...>) {
      ((e.empty() ? void(e = error_of<std::variant_alternative_t<I, U>, ^^void>(path + "<" + num(I) + ">"))
                  : void()),
       ...);
    }(std::make_index_sequence<std::variant_size_v<U>>());
    return e;
  } else if constexpr (std::same_as<U, std::string>) {
    return max_len_of(F) ? "" : here("std::string needs [[=cbot::max_len(n)]]");
  } else if constexpr (std::same_as<U, std::string_view> || is_span<U>) {
    return here(type() + " does not own its data");
  } else if constexpr (std::is_class_v<U>) {
    if (!std::is_aggregate_v<U>) return here(type() + " is not an aggregate");
    if (!std::meta::bases_of(^^U, std::meta::access_context::unchecked()).empty())
      return here(type() + " has base classes");
    std::string e;
    template for (constexpr auto m : fields<U>()) {
      if (e.empty())
        e = error_of<typename[:std::meta::type_of(m):], m>(
            (path.empty() ? "" : path + ".") + std::string(std::meta::identifier_of(m)));
    }
    return e;
  } else {
    return here(type() + " is not supported");
  }
}

// ---- the bounded part: domain -------------------------------------------------------------------

template <class T, std::meta::info F>
consteval big domain_of() {
  using U = std::remove_cv_t<T>;
  if constexpr (std::same_as<U, bool>) {
    return big(2);
  } else if constexpr (std::is_enum_v<U>) {
    return big(std::meta::enumerators_of(^^U).size());
  } else if constexpr (std::integral<U>) {
    constexpr auto r = range_of(F);
    if constexpr (r.has_value())
      return big(std::uint64_t(r->hi) - std::uint64_t(r->lo)) + big(1);
    else
      return big(1);  // in the tail
  } else if constexpr (is_optional<U>) {
    return domain_of<typename U::value_type, F>() + big(1);
  } else if constexpr (is_array<U>) {
    big d(1);
    for (std::size_t i = 0; i < std::tuple_size_v<U>; ++i) d = d.mul(domain_of<typename U::value_type, F>());
    return d;
  } else if constexpr (is_variant<U>) {
    return [&]<std::size_t... I>(std::index_sequence<I...>) {
      return (big(0) + ... + domain_of<std::variant_alternative_t<I, U>, ^^void>());
    }(std::make_index_sequence<std::variant_size_v<U>>());
  } else if constexpr (std::same_as<U, std::string>) {
    return big(*max_len_of(F) + 1);  // the length; the bytes go to the tail
  } else {
    big d(1);
    template for (constexpr auto m : fields<U>()) d = d.mul(domain_of<typename[:std::meta::type_of(m):], m>());
    return d;
  }
}

// ---- the tail: maximum bits ---------------------------------------------------------------------

// Elias-delta of x in 1..2^w (an integer of w bits after zigzag, plus one).
consteval std::size_t elias_max_bits(std::size_t w) {
  std::size_t l = w + 1, ll = std::size_t(std::bit_width(l));
  return 2 * ll - 1 + w;
}

template <class T, std::meta::info F>
consteval std::size_t tail_of() {
  using U = std::remove_cv_t<T>;
  if constexpr (std::same_as<U, bool> || std::is_enum_v<U>) {
    return 0;
  } else if constexpr (std::integral<U>) {
    if constexpr (range_of(F).has_value())
      return 0;
    else
      return elias_max_bits(sizeof(U) * 8);
  } else if constexpr (is_optional<U>) {
    return tail_of<typename U::value_type, F>();
  } else if constexpr (is_array<U>) {
    return std::tuple_size_v<U> * tail_of<typename U::value_type, F>();
  } else if constexpr (is_variant<U>) {
    return [&]<std::size_t... I>(std::index_sequence<I...>) {
      return std::max({std::size_t(0), tail_of<std::variant_alternative_t<I, U>, ^^void>()...});
    }(std::make_index_sequence<std::variant_size_v<U>>());
  } else if constexpr (std::same_as<U, std::string>) {
    return 8 * *max_len_of(F);
  } else {
    std::size_t n = 0;
    template for (constexpr auto m : fields<U>()) n += tail_of<typename[:std::meta::type_of(m):], m>();
    return n;
  }
}

// ---- the schema text (for the tag's schema check) -----------------------------------------------

template <class T, std::meta::info F>
consteval std::string describe() {
  using U = std::remove_cv_t<T>;
  if constexpr (std::same_as<U, bool>) {
    return "b";
  } else if constexpr (std::is_enum_v<U>) {
    std::string s = "e(";
    for (auto e : std::meta::enumerators_of(^^U)) s += std::string(std::meta::identifier_of(e)) + ",";
    return s + ")";
  } else if constexpr (std::integral<U>) {
    constexpr auto r = range_of(F);
    if constexpr (r.has_value()) return "i[" + num(r->lo) + "," + num(r->hi) + "]";
    else return (std::is_signed_v<U> ? "z" : "n") + num(sizeof(U) * 8);
  } else if constexpr (is_optional<U>) {
    return "?(" + describe<typename U::value_type, F>() + ")";
  } else if constexpr (is_array<U>) {
    return "[" + num(std::tuple_size_v<U>) + "](" + describe<typename U::value_type, F>() + ")";
  } else if constexpr (is_variant<U>) {
    return [&]<std::size_t... I>(std::index_sequence<I...>) {
      return ("|(" + ... + (describe<std::variant_alternative_t<I, U>, ^^void>() + ";")) + ")";
    }(std::make_index_sequence<std::variant_size_v<U>>());
  } else if constexpr (std::same_as<U, std::string>) {
    return "s" + num(*max_len_of(F));
  } else {
    std::string s = "{";
    template for (constexpr auto m : fields<U>())
      s += std::string(std::meta::identifier_of(m)) + ":" + describe<typename[:std::meta::type_of(m):], m>() + ";";
    return s + "}";
  }
}

// ---- bits of the tail ---------------------------------------------------------------------------

struct bit_writer {
  std::vector<std::uint8_t> bits;  // one 0/1 per entry, in order
  void put(std::uint64_t v, std::size_t n) {
    for (std::size_t i = n; i-- > 0;) bits.push_back(std::uint8_t((v >> i) & 1));
  }
};

struct bit_reader {
  std::span<const std::uint8_t> bits;
  std::size_t pos = 0;
  std::size_t left() const noexcept { return bits.size() - pos; }
  std::optional<std::uint64_t> get(std::size_t n) {
    if (n > left()) return std::nullopt;
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v = (v << 1) | bits[pos++];
    return v;
  }
};

__extension__ using u128 = unsigned __int128;

// Elias-delta of x >= 1 (x <= 2^64).
inline void put_elias(bit_writer& w, u128 x) {
  std::size_t l = 0;
  for (u128 t = x; t; t >>= 1) ++l;              // bit width of x: 1..65
  std::size_t ll = std::size_t(std::bit_width(l));  // 1..7
  w.put(0, ll - 1);
  w.put(l, ll);
  std::size_t rest = l - 1;  // x without its top bit
  if (rest > 64) return;     // cannot happen: x <= 2^64
  if (rest == 64)
    w.put(0, 64);  // x == 2^64
  else
    w.put(std::uint64_t(x) & ((rest == 0 ? 0 : (std::uint64_t(1) << rest) - 1)), rest);
}

inline std::optional<u128> get_elias(bit_reader& r) {
  std::size_t zeros = 0;
  for (;;) {
    auto b = r.get(1);
    if (!b) return std::nullopt;
    if (*b) break;
    if (++zeros > 6) return std::nullopt;  // no x up to 2^64 needs more
  }
  auto rest_l = r.get(zeros);
  if (!rest_l) return std::nullopt;
  std::size_t l = (std::size_t(1) << zeros) | std::size_t(*rest_l);
  if (l > 65) return std::nullopt;
  if (l == 65) {
    auto low = r.get(64);
    if (!low || *low) return std::nullopt;  // above 2^64
    return u128(1) << 64;
  }
  auto low = r.get(l - 1);
  if (!low) return std::nullopt;
  return (u128(1) << (l - 1)) | *low;
}

// ---- pack / unpack ------------------------------------------------------------------------------

template <class T, std::meta::info F>
big enc(const T& v, bit_writer& w) {
  using U = std::remove_cv_t<T>;
  if constexpr (std::same_as<U, bool>) {
    return big(v ? 1 : 0);
  } else if constexpr (std::is_enum_v<U>) {
    std::uint64_t i = 0;
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^U))) {
      if (v == [:e:]) return big(i);
      ++i;
    }
    throw std::invalid_argument("button data: an enum value that is not an enumerator");
  } else if constexpr (std::integral<U>) {
    constexpr auto r = range_of(F);
    if constexpr (r.has_value()) {
      if (std::cmp_less(v, r->lo) || std::cmp_greater(v, r->hi))
        throw std::out_of_range(std::format("button data: {} is outside range({}, {})", v, r->lo, r->hi));
      return big(std::uint64_t(v) - std::uint64_t(r->lo));
    } else {
      std::uint64_t zz;
      if constexpr (std::is_signed_v<U>)
        zz = (std::uint64_t(std::int64_t(v)) << 1) ^ std::uint64_t(std::int64_t(v) >> 63);
      else
        zz = std::uint64_t(v);
      put_elias(w, u128(zz) + 1);
      return big(0);
    }
  } else if constexpr (is_optional<U>) {
    if (!v) return big(0);
    return enc<typename U::value_type, F>(*v, w) + big(1);
  } else if constexpr (is_array<U>) {
    constexpr big d = domain_of<typename U::value_type, F>();
    big acc, place(1);  // the first element is the lowest digit
    for (std::size_t i = 0; i < std::tuple_size_v<U>; ++i) {
      acc = acc + enc<typename U::value_type, F>(v[i], w).mul(place);
      if (i + 1 < std::tuple_size_v<U>) place = place.mul(d);
    }
    return acc;
  } else if constexpr (is_variant<U>) {
    big out;
    [&]<std::size_t... I>(std::index_sequence<I...>) {
      big offset;
      ((v.index() == I ? void(out = offset + enc<std::variant_alternative_t<I, U>, ^^void>(std::get<I>(v), w))
                       : void(),
        offset = offset + domain_of<std::variant_alternative_t<I, U>, ^^void>()),
       ...);
    }(std::make_index_sequence<std::variant_size_v<U>>());
    if (v.valueless_by_exception()) throw std::invalid_argument("button data: a valueless variant");
    return out;
  } else if constexpr (std::same_as<U, std::string>) {
    constexpr std::size_t n = *max_len_of(F);
    if (v.size() > n) throw std::length_error(std::format("button data: a string of {} bytes, max_len is {}", v.size(), n));
    for (unsigned char c : v) w.put(c, 8);
    return big(v.size());
  } else {
    big acc, place(1);  // the first field is the lowest digit
    template for (constexpr auto m : fields<U>()) {
      constexpr big d = domain_of<typename[:std::meta::type_of(m):], m>();
      acc = acc + enc<typename[:std::meta::type_of(m):], m>(v.[:m:], w).mul(place);
      if constexpr (d != big(1)) place = place.mul(d);
    }
    return acc;
  }
}

// `idx` < domain_of<T, F>() by construction.
template <class T, std::meta::info F>
bool dec(T& out, const big& idx, bit_reader& r) {
  using U = std::remove_cv_t<T>;
  if constexpr (std::same_as<U, bool>) {
    out = idx.low() != 0;
    return true;
  } else if constexpr (std::is_enum_v<U>) {
    std::uint64_t i = 0;
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^U))) {
      if (idx.low() == i) {
        out = [:e:];
        return true;
      }
      ++i;
    }
    return false;
  } else if constexpr (std::integral<U>) {
    constexpr auto rg = range_of(F);
    if constexpr (rg.has_value()) {
      std::uint64_t raw = std::uint64_t(rg->lo) + idx.low();
      if constexpr (std::is_signed_v<U>)
        out = U(std::int64_t(raw));
      else
        out = U(raw);
      return true;
    } else {
      auto x = get_elias(r);
      if (!x) return false;
      std::uint64_t zz = std::uint64_t(*x - 1);
      if constexpr (std::is_signed_v<U>) {
        std::int64_t s = std::int64_t(zz >> 1) ^ -std::int64_t(zz & 1);
        if (!std::in_range<U>(s)) return false;
        out = U(s);
      } else {
        if (!std::in_range<U>(zz)) return false;
        out = U(zz);
      }
      return true;
    }
  } else if constexpr (is_optional<U>) {
    if (idx.is_zero()) {
      out.reset();
      return true;
    }
    return dec<typename U::value_type, F>(out.emplace(), idx - big(1), r);
  } else if constexpr (is_array<U>) {
    constexpr big d = domain_of<typename U::value_type, F>();
    big rest = idx;
    for (auto& x : out) {
      auto [q, rem] = rest.divmod(d);
      if (!dec<typename U::value_type, F>(x, rem, r)) return false;
      rest = q;
    }
    return true;
  } else if constexpr (is_variant<U>) {
    bool ok = false, found = false;
    big rest = idx;
    [&]<std::size_t... I>(std::index_sequence<I...>) {
      (([&] {
         if (found) return;
         constexpr big d = domain_of<std::variant_alternative_t<I, U>, ^^void>();
         if (rest < d) {
           found = true;
           ok = dec<std::variant_alternative_t<I, U>, ^^void>(out.template emplace<I>(), rest, r);
         } else {
           rest = rest - d;
         }
       }()),
       ...);
    }(std::make_index_sequence<std::variant_size_v<U>>());
    return ok;
  } else if constexpr (std::same_as<U, std::string>) {
    std::size_t n = std::size_t(idx.low());
    out.resize(n);
    for (auto& c : out) {
      auto b = r.get(8);
      if (!b) return false;
      c = char(*b);
    }
    return true;
  } else {
    big rest = idx;
    bool ok = true;
    template for (constexpr auto m : fields<U>()) {
      if (ok) {
        constexpr big d = domain_of<typename[:std::meta::type_of(m):], m>();
        if constexpr (d == big(1)) {
          ok = dec<typename[:std::meta::type_of(m):], m>(out.[:m:], big(0), r);
        } else {
          auto [q, rem] = rest.divmod(d);
          ok = dec<typename[:std::meta::type_of(m):], m>(out.[:m:], rem, r);
          rest = q;
        }
      }
    }
    return ok;
  }
}

}  // namespace cbot::button_schema::detail

export namespace cbot::button_schema {

// Why T cannot be button data, naming the field ("" if it can).
template <class T>
consteval std::string_view error() {
  if constexpr (!std::is_class_v<T>)
    return "button data must be a struct";
  else
    return std::define_static_string(detail::error_of<T, ^^void>(""));
}

}  // namespace cbot::button_schema

export namespace cbot {

// An aggregate whose every field has a finite encoding (spec D.2).
template <class T>
concept button_data = button_schema::error<T>().empty();

}  // namespace cbot

export namespace cbot::button_schema {

// The bounded part's number of values.
template <button_data T>
consteval cbot::detail::big domain() {
  return detail::domain_of<T, ^^void>();
}
// The tail's most bits (0: the type has no tail).
template <button_data T>
consteval std::size_t tail_bits() {
  return detail::tail_of<T, ^^void>();
}
// Bits of the largest packed value.
template <button_data T>
consteval std::size_t max_bits() {
  auto d = domain<T>();
  std::size_t t = tail_bits<T>();
  return (d - cbot::detail::big(1)).bit_length() + (t ? t + 1 : 0);
}
// The schema as text: field names, kinds and domains (what the tag's schema check hashes).
template <button_data T>
consteval std::string_view text() {
  return std::define_static_string(detail::describe<T, ^^void>());
}

// The value in two parts: the bounded number V and the tail bits.
struct parts {
  cbot::detail::big bounded;
  std::vector<std::uint8_t> tail;  // 0/1 each
};

template <class T>
parts pack_parts(const T& v) {
  static_assert(button_data<T>, error<T>());
  detail::bit_writer w;
  auto idx = detail::enc<T, ^^void>(v, w);
  return {idx, std::move(w.bits)};
}

template <class T>
std::optional<T> unpack_parts(const cbot::detail::big& bounded, std::span<const std::uint8_t> tail) {
  static_assert(button_data<T>, error<T>());
  if (!(bounded < domain<T>())) return std::nullopt;
  detail::bit_reader rd{tail};
  T out{};
  if (!detail::dec<T, ^^void>(out, bounded, rd) || rd.left() != 0) return std::nullopt;
  return out;
}

// The value as one number M = V + D * U (U: a leading 1, then the tail bits; no U for a type
// without a tail). std::out_of_range / std::length_error / std::invalid_argument for a value that
// breaks the schema (outside a range, a string too long) or does not fit in 512 bits.
template <class T>
cbot::detail::big pack(const T& v) {
  auto p = pack_parts(v);
  if constexpr (tail_bits<T>() == 0) {
    return p.bounded;
  } else {
    cbot::detail::big u(1);
    for (auto b : p.tail) u = u.mul_add(2, b);
    return p.bounded + domain<T>().mul(u);
  }
}

// The value of M, or nullopt when M is not one.
template <class T>
std::optional<T> unpack(const cbot::detail::big& m) {
  static_assert(button_data<T>, error<T>());
  constexpr auto d = domain<T>();
  if constexpr (tail_bits<T>() == 0) {
    return unpack_parts<T>(m, {});
  } else {
    auto [u, idx] = m.divmod(d);
    if (u.is_zero()) return std::nullopt;  // the tail has a leading 1
    std::vector<std::uint8_t> bits(u.bit_length() - 1);
    for (std::size_t i = 0; i < bits.size(); ++i) bits[i] = u.bit(bits.size() - 1 - i) ? 1 : 0;
    return unpack_parts<T>(idx, bits);
  }
}

}  // namespace cbot::button_schema
