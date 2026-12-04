module;
// yyjson's accessors are `static inline`; exported templates may not use TU-local functions,
// so make them plain inline (external linkage) for this unit
#define yyjson_api_inline inline
#include <yyjson.h>
export module cbot.json;
import std;
import cbot.boxed;

// JSON <-> C++ structs via C++26 static reflection. Rules:
//  * key = member name; a trailing '_' is dropped (`from_` <-> "from")
//  * bool, integers (range-checked), floating point, std::string, enums (enumerator name),
//    nested structs, std::vector, std::map<std::string, V> (an object), std::optional /
//    cbot::boxed / std::shared_ptr (absent or null = empty;
//    empty ones are not written), raw_json (subtree kept as text)
//  * std::variant: an object goes to the alternative whose `static constexpr std::string_view
//    json_type` matches its "type" key (or the key named by `json_tag`, e.g. "status"); anything
//    else (and objects when no alternative is tagged) by JSON kind (number / string / object / array).
//    A tagged struct always writes its tag. A class deriving publicly from a std::variant is
//    (de)serialized as that variant (for self-recursive unions).
//  * unknown keys are ignored; a missing member without default initializer is an error
//  * a type with `to_json() const` is written as whatever that returns (write-only)
export namespace cbot::json {

struct raw_json {
  std::string text;  // empty = absent / null
  bool operator==(const raw_json&) const = default;
};

// Raw JSON text of a top-level member ("" if absent).
std::string extract(std::string_view json, std::string_view key);

// Top-level members of a JSON object in order: string values unquoted, others as JSON text.
std::vector<std::pair<std::string, std::string>> fields(std::string_view object_json);

// Top-level members of a JSON object in order, each value as its JSON text; an error ("expected
// object, got string", "invalid JSON at offset ...") for anything else.
std::expected<std::vector<std::pair<std::string, std::string>>, std::string> members(std::string_view object_json);

// Unqualified name of a (non-template) type: type_name<vote>() == "vote".
template <class T>
consteval std::string_view type_name() {
  return std::meta::identifier_of(^^T);
}

// Namespace-qualified name without the leading "::": qualified_name<app::signup>() == "app::signup".
template <class T>
consteval std::string_view qualified_name() {
  std::string out(std::meta::identifier_of(^^T));
  for (auto p = std::meta::parent_of(^^T); p != ^^::; p = std::meta::parent_of(p))
    if (std::meta::has_identifier(p)) out = std::string(std::meta::identifier_of(p)) + "::" + out;
  return std::define_static_string(out);
}

// Enumerator name, "?" if `value` is not an enumerator.
template <class E>
  requires std::is_enum_v<E>
constexpr std::string_view enum_name(E value) {
  template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E))) {
    if (value == [:e:]) return std::meta::identifier_of(e);
  }
  return "?";
}

template <class E>
  requires std::is_enum_v<E>
constexpr std::optional<E> enum_from(std::string_view name) {
  template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E))) {
    if (name == std::meta::identifier_of(e)) return [:e:];
  }
  return std::nullopt;
}

// "<qualified enum>.<enumerator>", e.g. enum_key(app::signup::age) == "app::signup.age".
template <class E>
  requires std::is_enum_v<E>
std::string enum_key(E value) {
  return std::format("{}.{}", qualified_name<E>(), enum_name(value));
}

}  // namespace cbot::json

namespace cbot::json::detail {

struct failure {
  std::string path;
  std::string what;
};

[[noreturn]] void fail(const std::string& path, std::string what) { throw failure{path, std::move(what)}; }

template <class T> inline constexpr bool is_optional = false;
template <class T> inline constexpr bool is_optional<std::optional<T>> = true;
template <class T> inline constexpr bool is_shared = false;
template <class T> inline constexpr bool is_shared<std::shared_ptr<T>> = true;
template <class T> inline constexpr bool is_boxed = false;
template <class T> inline constexpr bool is_boxed<cbot::boxed<T>> = true;
template <class T> inline constexpr bool is_vector = false;
template <class T> inline constexpr bool is_vector<std::vector<T>> = true;
template <class T> inline constexpr bool is_map = false;
template <class V> inline constexpr bool is_map<std::map<std::string, V>> = true;  // a JSON object
template <class T> inline constexpr bool is_variant = false;
template <class... A> inline constexpr bool is_variant<std::variant<A...>> = true;

template <class T>
concept nullable = is_optional<T> || is_shared<T> || is_boxed<T>;

template <class T>
concept custom = requires(const T& t) { t.to_json(); };

template <class T>
concept tagged = requires {
  { T::json_type } -> std::convertible_to<std::string_view>;
};

template <class T>
consteval std::string_view tag_key() {
  if constexpr (requires { T::json_tag; }) return T::json_tag;
  else return "type";
}

// A class deriving publicly from a std::variant (self-recursive unions such as tg::rich_text) is
// (de)serialized as that variant.
template <class T>
consteval std::meta::info variant_base() {
  std::meta::info out{};
  if constexpr (std::is_class_v<T> && !is_variant<T>) {
    template for (constexpr auto b :
                  std::define_static_array(std::meta::bases_of(^^T, std::meta::access_context::unprivileged()))) {
      using B = [:std::meta::type_of(b):];
      if constexpr (is_variant<B>) out = std::meta::type_of(b);
    }
  }
  return out;
}

template <class T>
concept variant_class = variant_base<T>() != std::meta::info{};

template <class T>
  requires variant_class<T>
using variant_base_t = [:variant_base<T>():];

// Aggregates count as serializable without looking at their fields (self-recursive types).
template <class T>
consteval bool check_serializable() {
  if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T> || std::same_as<T, std::string> ||
                std::same_as<T, raw_json>)
    return true;
  else if constexpr (is_optional<T> || is_vector<T> || is_boxed<T>)
    return check_serializable<typename T::value_type>();
  else if constexpr (is_map<T>)
    return check_serializable<typename T::mapped_type>();
  else if constexpr (is_shared<T>)
    return check_serializable<std::remove_const_t<typename T::element_type>>();
  else if constexpr (is_variant<T>)
    return []<class... A>(std::type_identity<std::variant<A...>>) {
      return (check_serializable<A>() && ...);
    }(std::type_identity<T>{});
  else if constexpr (variant_class<T>)
    return true;
  else
    return std::is_class_v<T> && std::is_aggregate_v<T>;
}

consteval std::string_view key_of(std::meta::info member) {
  auto n = std::meta::identifier_of(member);
  if (n.ends_with('_')) n.remove_suffix(1);
  return n;
}

template <class T>
consteval auto members_of() {
  return std::define_static_array(
      std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged()));
}

template <class T>
consteval auto bases_of() {
  return std::define_static_array(std::meta::bases_of(^^T, std::meta::access_context::unprivileged()));
}

std::string text_of(yyjson_val* v) {
  std::size_t len = 0;
  char* s = yyjson_val_write(v, 0, &len);
  if (!s) throw std::runtime_error("json: write failed");
  std::string out(s, len);
  std::free(s);
  return out;
}

template <class T>
void read(yyjson_val* v, T& out, std::string& path);

template <class A>
bool kind_matches(yyjson_val* v) {
  if constexpr (std::same_as<A, bool>) return yyjson_is_bool(v);
  else if constexpr (std::integral<A>) return yyjson_is_int(v);
  else if constexpr (std::floating_point<A>) return yyjson_is_num(v);
  else if constexpr (std::same_as<A, std::string> || std::is_enum_v<A>) return yyjson_is_str(v);
  else if constexpr (is_vector<A>) return yyjson_is_arr(v);
  else return yyjson_is_obj(v);
}

template <class... A>
void read_variant(yyjson_val* v, std::variant<A...>& out, std::string& path) {
  bool done = false;
  if (yyjson_is_obj(v) && (tagged<A> || ...)) {
    std::string_view type;
    (
        [&] {
          if constexpr (tagged<A>) {
            if (done) return;
            constexpr std::string_view key = tag_key<A>();
            yyjson_val* t = yyjson_obj_getn(v, key.data(), key.size());
            if (!t || !yyjson_is_str(t)) return;
            type = std::string_view(yyjson_get_str(t), yyjson_get_len(t));
            if (type != A::json_type) return;
            A a{};
            read(v, a, path);
            out = std::move(a);
            done = true;
          }
        }(),
        ...);
    if (!done) fail(path, type.empty() ? std::string("missing type tag") : std::format("unknown type \"{}\"", type));
    return;
  }
  (
      [&] {
        if constexpr (!tagged<A>) {
          if (!done && kind_matches<A>(v)) {
            A a{};
            read(v, a, path);
            out = std::move(a);
            done = true;
          }
        }
      }(),
      ...);
  if (!done) fail(path, std::format("unexpected {}", yyjson_get_type_desc(v)));
}

// Public bases first, then own members, all in the same JSON object.
template <class T>
void read_fields([[maybe_unused]] yyjson_val* v, T& out, std::string& path) {
  template for (constexpr auto b : bases_of<T>()) {
    using B = [:std::meta::type_of(b):];
    read_fields(v, static_cast<B&>(out), path);
  }
  template for (constexpr auto m : members_of<T>()) {
    constexpr std::string_view key = key_of(m);
    using F = std::remove_cvref_t<decltype(out.[:m:])>;
    auto mark = path.size();
    if (!path.empty()) path += '.';
    path += key;
    yyjson_val* f = yyjson_obj_getn(v, key.data(), key.size());
    if (f && !yyjson_is_null(f)) {
      read(f, out.[:m:], path);
    } else if constexpr (nullable<F> || std::same_as<F, raw_json>) {
      out.[:m:] = F{};
    } else if constexpr (!std::meta::has_default_member_initializer(m)) {
      fail(path, "missing");
    }
    path.resize(mark);
  }
}

template <class T>
void read_struct(yyjson_val* v, T& out, std::string& path) {
  if (!yyjson_is_obj(v)) fail(path, std::format("expected object, got {}", yyjson_get_type_desc(v)));
  read_fields(v, out, path);
}

template <class T>
void read(yyjson_val* v, T& out, std::string& path) {
  static_assert(!custom<T>, "json: types with to_json() are write-only");
  if constexpr (std::same_as<T, raw_json>) {
    out.text = yyjson_is_null(v) ? std::string() : text_of(v);
  } else if constexpr (std::same_as<T, bool>) {
    if (!yyjson_is_bool(v)) fail(path, "expected boolean");
    out = yyjson_get_bool(v);
  } else if constexpr (std::integral<T>) {
    if (!yyjson_is_int(v)) fail(path, "expected integer");
    bool ok = yyjson_is_sint(v) ? std::in_range<T>(yyjson_get_sint(v)) : std::in_range<T>(yyjson_get_uint(v));
    if (!ok) fail(path, "integer out of range");
    out = yyjson_is_sint(v) ? T(yyjson_get_sint(v)) : T(yyjson_get_uint(v));
  } else if constexpr (std::floating_point<T>) {
    if (!yyjson_is_num(v)) fail(path, "expected number");
    out = T(yyjson_get_num(v));
  } else if constexpr (std::same_as<T, std::string>) {
    if (!yyjson_is_str(v)) fail(path, "expected string");
    out.assign(yyjson_get_str(v), yyjson_get_len(v));
  } else if constexpr (std::is_enum_v<T>) {
    if (!yyjson_is_str(v)) fail(path, "expected string");
    std::string_view s(yyjson_get_str(v), yyjson_get_len(v));
    auto e = enum_from<T>(s);
    if (!e) fail(path, std::format("unknown value \"{}\"", s));
    out = *e;
  } else if constexpr (is_optional<T>) {
    typename T::value_type x{};
    read(v, x, path);
    out = std::move(x);
  } else if constexpr (is_boxed<T>) {
    read(v, out.emplace(), path);
  } else if constexpr (is_shared<T>) {
    auto p = std::make_shared<std::remove_const_t<typename T::element_type>>();
    read(v, *p, path);
    out = std::move(p);
  } else if constexpr (is_map<T>) {
    if (!yyjson_is_obj(v)) fail(path, "expected object");
    out.clear();
    std::size_t idx, max;
    yyjson_val *key, *item;
    yyjson_obj_foreach(v, idx, max, key, item) {
      std::string k(yyjson_get_str(key), yyjson_get_len(key));
      auto mark = path.size();
      if (!path.empty()) path += '.';
      path += k;
      typename T::mapped_type x{};
      read(item, x, path);
      out.insert_or_assign(std::move(k), std::move(x));
      path.resize(mark);
    }
  } else if constexpr (is_vector<T>) {
    if (!yyjson_is_arr(v)) fail(path, "expected array");
    out.clear();
    std::size_t idx, max;
    yyjson_val* item;
    yyjson_arr_foreach(v, idx, max, item) {
      auto mark = path.size();
      path += std::format("[{}]", idx);
      typename T::value_type x{};
      read(item, x, path);
      out.push_back(std::move(x));
      path.resize(mark);
    }
  } else if constexpr (is_variant<T>) {
    read_variant(v, out, path);
  } else if constexpr (variant_class<T>) {
    read_variant(v, static_cast<variant_base_t<T>&>(out), path);
  } else {
    static_assert(std::is_aggregate_v<T>, "json: unsupported type");
    read_struct(v, out, path);
  }
}

template <class T>
yyjson_mut_val* write(yyjson_mut_doc* d, const T& v);

template <class T>
void write_fields([[maybe_unused]] yyjson_mut_doc* d, [[maybe_unused]] yyjson_mut_val* obj, const T& v) {
  template for (constexpr auto b : bases_of<T>()) {
    using B = [:std::meta::type_of(b):];
    write_fields(d, obj, static_cast<const B&>(v));
  }
  template for (constexpr auto m : members_of<T>()) {
    constexpr std::string_view key = key_of(m);
    const auto& f = v.[:m:];
    using F = std::remove_cvref_t<decltype(f)>;
    bool skip = false;
    if constexpr (nullable<F>) skip = !f;
    if constexpr (std::same_as<F, raw_json>) skip = f.text.empty();
    if (!skip) yyjson_mut_obj_add(obj, yyjson_mut_strn(d, key.data(), key.size()), write(d, f));
  }
}

template <class T>
yyjson_mut_val* write(yyjson_mut_doc* d, const T& v) {
  if constexpr (custom<T>) {
    return write(d, v.to_json());
  } else if constexpr (std::same_as<T, raw_json>) {
    if (v.text.empty()) return yyjson_mut_null(d);
    yyjson_doc* doc = yyjson_read(v.text.data(), v.text.size(), 0);
    if (!doc) throw std::runtime_error("json: raw_json holds invalid JSON");
    auto* copy = yyjson_val_mut_copy(d, yyjson_doc_get_root(doc));
    yyjson_doc_free(doc);
    return copy;
  } else if constexpr (std::same_as<T, bool>) {
    return yyjson_mut_bool(d, v);
  } else if constexpr (std::signed_integral<T>) {
    return yyjson_mut_sint(d, v);
  } else if constexpr (std::unsigned_integral<T>) {
    return yyjson_mut_uint(d, v);
  } else if constexpr (std::floating_point<T>) {
    return yyjson_mut_real(d, double(v));
  } else if constexpr (std::same_as<T, std::string>) {
    return yyjson_mut_strncpy(d, v.data(), v.size());
  } else if constexpr (std::is_enum_v<T>) {
    std::string_view name = enum_name(v);
    return yyjson_mut_strn(d, name.data(), name.size());  // static storage: no copy needed
  } else if constexpr (nullable<T>) {
    return v ? write(d, *v) : yyjson_mut_null(d);
  } else if constexpr (is_map<T>) {
    auto* obj = yyjson_mut_obj(d);
    for (const auto& [k, x] : v) yyjson_mut_obj_add(obj, yyjson_mut_strncpy(d, k.data(), k.size()), write(d, x));
    return obj;
  } else if constexpr (is_vector<T>) {
    auto* arr = yyjson_mut_arr(d);
    for (const auto& x : v) yyjson_mut_arr_append(arr, write(d, x));
    return arr;
  } else if constexpr (is_variant<T>) {
    return std::visit([&](const auto& a) { return write(d, a); }, v);
  } else if constexpr (variant_class<T>) {
    return write(d, static_cast<const variant_base_t<T>&>(v));
  } else {
    static_assert(std::is_aggregate_v<T>, "json: unsupported type");
    auto* obj = yyjson_mut_obj(d);
    if constexpr (tagged<T>) {
      constexpr std::string_view key = tag_key<T>(), type = T::json_type;
      yyjson_mut_obj_add(obj, yyjson_mut_strn(d, key.data(), key.size()), yyjson_mut_strn(d, type.data(), type.size()));
    }
    write_fields(d, obj, v);
    return obj;
  }
}

struct doc_free {
  void operator()(yyjson_doc* d) const noexcept { yyjson_doc_free(d); }
};
struct mut_doc_free {
  void operator()(yyjson_mut_doc* d) const noexcept { yyjson_mut_doc_free(d); }
};

// A document that fits is read into this thread's buffer (yyjson's pool allocator): no malloc/free
// per parse. The pool serves several live documents while it has room; a document it cannot hold is
// read again with the default allocator.
struct read_pool {
  static constexpr std::size_t size = 64 * 1024;
  std::unique_ptr<std::byte[]> buf = std::make_unique<std::byte[]>(size);
  yyjson_alc alc{};
  bool ok = yyjson_alc_pool_init(&alc, buf.get(), size);
};
inline yyjson_alc* thread_pool() {
  thread_local read_pool p;
  return p.ok ? &p.alc : nullptr;
}

std::unique_ptr<yyjson_doc, doc_free> read_doc(std::string_view json, std::string& error) {
  yyjson_read_err err{};
  auto* doc = yyjson_read_opts(const_cast<char*>(json.data()), json.size(), 0, thread_pool(), &err);
  if (!doc && err.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
    doc = yyjson_read_opts(const_cast<char*>(json.data()), json.size(), 0, nullptr, &err);
  if (!doc) error = std::format("invalid JSON at offset {}: {}", err.pos, err.msg ? err.msg : "?");
  return std::unique_ptr<yyjson_doc, doc_free>(doc);
}

// Fast paths for the values a KV store holds most (a string, a counter, a flag), without yyjson. They
// take only text whose meaning is plain; anything else (escapes, non-ASCII, a number out of range, a
// malformed value) goes to yyjson, which decides and words the error.
inline std::optional<std::string_view> plain_string(std::string_view json) noexcept {
  if (json.size() < 2 || json.front() != '"' || json.back() != '"') return std::nullopt;
  auto inner = json.substr(1, json.size() - 2);
  for (unsigned char c : inner)
    if (c < 0x20 || c >= 0x80 || c == '"' || c == '\\') return std::nullopt;
  return inner;
}
template <class T>
bool plain_integer(std::string_view json, T& out) noexcept {
  auto digits = json;
  if (std::signed_integral<T> && digits.starts_with('-')) digits.remove_prefix(1);
  if (digits.empty() || (digits.size() > 1 && digits.front() == '0')) return false;  // JSON: no leading zero
  if (!std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; })) return false;
  auto [p, ec] = std::from_chars(json.data(), json.data() + json.size(), out);
  return ec == std::errc() && p == json.data() + json.size();
}

}  // namespace cbot::json::detail

export namespace cbot::json {

// What parse/serialize/db/state accept: bool, numbers, std::string, enums, raw_json, aggregates, and
// optional / shared_ptr / vector / variant of those.
template <class T>
concept serializable = detail::check_serializable<T>();

// Reads `json` into `out`, which must be freshly constructed (T{}): a field the JSON does not have
// keeps its value. The value is built where it will live (no moves of it): the storage facades read
// into the optional they return. Errors name the path of the offending value, e.g.
// "result.chat.id: expected integer"; `at` is the path of `json` itself (prefixed to the error's).
template <class T>
  requires serializable<T>
std::expected<void, std::string> parse_into(std::string_view json, T& out, std::string_view at = {}) {
  if constexpr (std::same_as<T, std::string>) {
    if (auto s = detail::plain_string(json)) {
      out.assign(*s);
      return {};
    }
  } else if constexpr (std::same_as<T, bool>) {
    if (json == "true" || json == "false") {
      out = json == "true";
      return {};
    }
  } else if constexpr (std::integral<T>) {
    if (detail::plain_integer(json, out)) return {};
  }
  std::string error;
  auto doc = detail::read_doc(json, error);
  if (!doc) return std::unexpected(at.empty() ? std::move(error) : std::format("{}: {}", at, error));
  try {
    std::string path(at);
    detail::read(yyjson_doc_get_root(doc.get()), out, path);
    return {};
  } catch (const detail::failure& f) {
    return std::unexpected(f.path.empty() ? f.what : std::format("{}: {}", f.path, f.what));
  }
}

template <class T>
  requires serializable<T>
std::expected<T, std::string> parse(std::string_view json) {
  T out{};
  if (auto r = parse_into(json, out); !r) return std::unexpected(std::move(r.error()));
  return out;
}

// Types with `to_json() const` are accepted here only.
template <class T>
  requires serializable<T> || detail::custom<T>
std::string serialize(const T& value) {
  std::unique_ptr<yyjson_mut_doc, detail::mut_doc_free> doc(yyjson_mut_doc_new(nullptr));
  yyjson_mut_doc_set_root(doc.get(), detail::write(doc.get(), value));
  std::size_t len = 0;
  char* s = yyjson_mut_write(doc.get(), 0, &len);
  if (!s) throw std::runtime_error("json: write failed");
  std::string out(s, len);
  std::free(s);
  return out;
}

}  // namespace cbot::json

namespace cbot::json {

std::string extract(std::string_view json, std::string_view key) {
  std::string error;
  auto doc = detail::read_doc(json, error);
  if (!doc) return {};
  yyjson_val* v = yyjson_obj_getn(yyjson_doc_get_root(doc.get()), key.data(), key.size());
  return v ? detail::text_of(v) : std::string();
}

std::expected<std::vector<std::pair<std::string, std::string>>, std::string> members(std::string_view object_json) {
  std::string error;
  auto doc = detail::read_doc(object_json, error);
  if (!doc) return std::unexpected(std::move(error));
  yyjson_val* root = yyjson_doc_get_root(doc.get());
  if (!yyjson_is_obj(root)) return std::unexpected(std::format("expected object, got {}", yyjson_get_type_desc(root)));
  std::vector<std::pair<std::string, std::string>> out;
  std::size_t idx, max;
  yyjson_val *k, *v;
  yyjson_obj_foreach(root, idx, max, k, v) out.emplace_back(std::string(yyjson_get_str(k), yyjson_get_len(k)), detail::text_of(v));
  return out;
}

std::vector<std::pair<std::string, std::string>> fields(std::string_view object_json) {
  std::string error;
  auto doc = detail::read_doc(object_json, error);
  if (!doc) throw std::runtime_error("json::fields: " + error);
  yyjson_val* root = yyjson_doc_get_root(doc.get());
  if (!yyjson_is_obj(root)) throw std::runtime_error("json::fields: not an object");
  std::vector<std::pair<std::string, std::string>> out;
  std::size_t idx, max;
  yyjson_val *k, *v;
  yyjson_obj_foreach(root, idx, max, k, v) {
    std::string key(yyjson_get_str(k), yyjson_get_len(k));
    out.emplace_back(std::move(key), yyjson_is_str(v) ? std::string(yyjson_get_str(v), yyjson_get_len(v))
                                                       : detail::text_of(v));
  }
  return out;
}

}  // namespace cbot::json
