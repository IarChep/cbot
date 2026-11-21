// Button data <-> callback_data (spec part D). The number behind the text is
//   N = id + 2^16 * (check + 2^12 * M)
// where id is the type's id (16 bits: [[=cbot::button_id(n)]] or a hash of its qualified name),
// check is a hash of its schema (12 bits) and M the packed value (button_schema::pack). A button of
// an old schema keeps its id but fails the check: it is reported stale instead of being decoded into
// wrong values. id 0 is kept for data stored on the server (spec D.5).
export module cbot.button;
import std;
export import cbot.button.bignum;
export import cbot.button.text;
export import cbot.button.annotations;
export import cbot.button.schema;
import cbot.button.hmac;

namespace cbot::button_detail {

constexpr std::uint64_t fnv1a64(std::string_view s) noexcept {
  std::uint64_t h = 0xcbf29ce484222325ull;
  for (unsigned char c : s) {
    h ^= c;
    h *= 0x100000001b3ull;
  }
  return h;
}

// "ns::inner::type": stable across builds (identifier_of/parent_of, not display_string_of).
template <class T>
consteval std::string qualified_name() {
  std::string out(std::meta::identifier_of(^^T));
  for (auto p = std::meta::parent_of(^^T); p != ^^::; p = std::meta::parent_of(p))
    if (std::meta::has_identifier(p)) out = std::string(std::meta::identifier_of(p)) + "::" + out;
  return out;
}

inline alphabet g_alphabet = alphabet::utf8;
inline std::string g_secret;  // config button_secret: set before the shards start, then only read

inline constexpr std::uint64_t sig_space = std::uint64_t(1) << 32;

// The first 32 bits of HMAC-SHA256(secret, id | check | M).
inline std::uint64_t signature(std::uint16_t id, std::uint16_t check, const cbot::detail::big& m) {
  std::array<std::uint8_t, 4 + cbot::detail::big::words * 8> msg{};
  msg[0] = std::uint8_t(id);
  msg[1] = std::uint8_t(id >> 8);
  msg[2] = std::uint8_t(check);
  msg[3] = std::uint8_t(check >> 8);
  auto mb = m.bytes();
  std::ranges::copy(mb, msg.begin() + 4);
  auto key = std::span(reinterpret_cast<const std::uint8_t*>(g_secret.data()), g_secret.size());
  auto mac = cbot::hmac::hmac_sha256(key, msg);
  return std::uint64_t(mac[0]) << 24 | std::uint64_t(mac[1]) << 16 | std::uint64_t(mac[2]) << 8 | mac[3];
}

template <class T>
consteval bool is_signed_button() {
  return !std::meta::annotations_of_with_type(^^T, ^^cbot::signed_button).empty();
}

}  // namespace cbot::button_detail

export namespace cbot {

inline constexpr std::uint64_t button_id_space = 1u << 16;
inline constexpr std::uint64_t button_check_space = 1u << 12;

struct button_tag_t {
  std::uint16_t id;     // 1..65535; 0 = stored on the server
  std::uint16_t check;  // 0..4095
};

template <button_data T>
consteval button_tag_t button_tag() {
  std::uint64_t id;
  auto explicit_id = std::meta::annotations_of_with_type(^^T, ^^cbot::button_id);
  if (!explicit_id.empty()) {
    id = std::meta::extract<cbot::button_id>(explicit_id[0]).id;
    if (id == 0) throw std::meta::exception(u8"button_id(0) is reserved for data stored on the server", ^^T);
  } else {
    id = button_detail::fnv1a64(button_detail::qualified_name<T>()) % button_id_space;
    if (id == 0) id = 1;
  }
  return {std::uint16_t(id), std::uint16_t(button_detail::fnv1a64(button_schema::text<T>()) % button_check_space)};
}

// The alphabet of every button the process makes and reads (config callback_alphabet). Set it
// before the shards start; it is only read afterwards.
inline alphabet button_alphabet() noexcept { return button_detail::g_alphabet; }
inline void set_button_alphabet(alphabet a) noexcept { button_detail::g_alphabet = a; }
// The key of [[=cbot::signed_button]] types (config button_secret). Set it before the shards start.
inline void set_button_secret(std::string secret) { button_detail::g_secret = std::move(secret); }

// callback_data for `v`. std::length_error when it does not fit in 64 bytes; std::out_of_range /
// std::invalid_argument for a value outside its schema.
template <button_data T>
std::string encode_button(const T& v, alphabet a = button_alphabet()) {
  constexpr auto tag = button_tag<T>();
  auto m = button_schema::pack(v);
  if constexpr (button_detail::is_signed_button<T>()) {
    if (button_detail::g_secret.empty())
      throw std::logic_error("a signed button needs a secret (config button_secret, set_button_secret)");
    m = m.mul_add(button_detail::sig_space, button_detail::signature(tag.id, tag.check, m));
  }
  auto n = m.mul_add(button_check_space, tag.check).mul_add(button_id_space, tag.id);
  return button_text::encode(n, a);
}

// The tag of callback_data, if it is a text over `a` (which type to route it to).
inline std::optional<button_tag_t> peek_tag(std::string_view data, alphabet a = button_alphabet()) {
  auto n = button_text::decode(data, a);
  if (!n) return std::nullopt;
  auto [rest, id] = n->divmod(button_id_space);
  auto check = rest.divmod(button_check_space).second;
  return button_tag_t{std::uint16_t(id), std::uint16_t(check)};
}

enum class button_status {
  ok,
  stale,    // T's id, but another schema (or no value of T): an old button
  invalid,  // not T's at all: another type, a raw string, forged bytes
};

template <class T>
struct decoded_button {
  button_status status;
  std::optional<T> value;
};

template <button_data T>
decoded_button<T> decode_button(std::string_view data, alphabet a = button_alphabet()) {
  constexpr auto tag = button_tag<T>();
  auto n = button_text::decode(data, a);
  if (!n) return {button_status::invalid, std::nullopt};
  auto [rest, id] = n->divmod(button_id_space);
  if (id != tag.id) return {button_status::invalid, std::nullopt};
  auto [m, check] = rest.divmod(button_check_space);
  if (check != tag.check) return {button_status::stale, std::nullopt};
  if constexpr (button_detail::is_signed_button<T>()) {
    auto [value, sig] = m.divmod(button_detail::sig_space);
    // a forgery is not an old button; the 32-bit compare is a single operation (constant time)
    if (button_detail::g_secret.empty() || (sig ^ button_detail::signature(tag.id, tag.check, value)) != 0)
      return {button_status::invalid, std::nullopt};
    m = value;
  }
  auto v = button_schema::unpack<T>(m);
  if (!v) return {button_status::stale, std::nullopt};
  return {button_status::ok, std::move(v)};
}

}  // namespace cbot
