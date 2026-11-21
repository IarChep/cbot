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

// callback_data for `v`. std::length_error when it does not fit in 64 bytes; std::out_of_range /
// std::invalid_argument for a value outside its schema.
template <button_data T>
std::string encode_button(const T& v, alphabet a = button_alphabet()) {
  constexpr auto tag = button_tag<T>();
  auto n = button_schema::pack(v).mul_add(button_check_space, tag.check).mul_add(button_id_space, tag.id);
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
  auto v = button_schema::unpack<T>(m);
  if (!v) return {button_status::stale, std::nullopt};
  return {button_status::ok, std::move(v)};
}

}  // namespace cbot
