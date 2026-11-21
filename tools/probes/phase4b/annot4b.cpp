// Plan 4b probes (2026-11-21): handler annotations with strings, guard<&fn>, texts checked by
// std::format_string from a default member initializer, enum counts, field annotations.
#include <meta>
#include <format>
#include <string_view>
#include <optional>
#include <cstdint>
#include <algorithm>

template <std::size_t N> struct fixed_string {
  char v[N]{};
  consteval fixed_string(const char (&s)[N]) { std::copy_n(s, N, v); }
  constexpr std::string_view view() const { return {v, N - 1}; }
};
namespace on {
template <std::size_t N, std::size_t M = 1> struct command_t { fixed_string<N> name; fixed_string<M> desc; };
template <std::size_t N> consteval command_t<N> command(const char (&n)[N]) { return {n, ""}; }
template <std::size_t N, std::size_t M> consteval command_t<N, M> command(const char (&n)[N], const char (&d)[M]) { return {n, d}; }
struct button_t {}; inline constexpr button_t button{};
}
template <auto F> struct guard {};
struct range { std::int64_t lo, hi; };
struct context {};
bool is_admin(const context&) { return true; }

struct open_book { [[=range{1, 1000000}]] std::int32_t book; [[=range{1, 999}]] std::int16_t page; };
enum class sort { a, b, c, d };

struct catalog {
  struct texts { std::string_view title = "Catalog: {} books"; std::string_view empty = "Nothing"; };
  bool mod_guard(const context&) const { return true; }
  [[=on::command("catalog", "Book catalog")]] void open(context&);
  [[=on::command("ban"), =guard<&is_admin>{}, =guard<&catalog::mod_guard>{}]] void ban(context&);
  [[=on::button]] void show(context&, open_book);
};

// read a command annotation of any <N, M> by splicing its type in a template for
consteval std::size_t count_members() { return std::meta::members_of(^^catalog, std::meta::access_context::unchecked()).size(); }
template <std::meta::info M>
constexpr std::string_view desc_of() {
  template for (constexpr auto a : std::define_static_array(std::meta::annotations_of(M))) {
    using T = [:std::meta::remove_cv(std::meta::type_of(a)):];
    if constexpr (requires(const T& t) { t.desc; }) return std::define_static_string(std::meta::extract<T>(a).desc.view());
  }
  return "";
}
static_assert(desc_of<^^catalog::open>() == "Book catalog");
consteval int guards_on_ban() {
  int n = 0;
  for (auto a : std::meta::annotations_of(^^catalog::ban))
    if (std::meta::has_template_arguments(std::meta::type_of(a)) && std::meta::template_of(std::meta::type_of(a)) == ^^guard) ++n;
  return n;
}
static_assert(guards_on_ban() == 2);
consteval std::int64_t page_hi() {
  auto ctx = std::meta::access_context::unchecked();
  auto m = std::meta::nonstatic_data_members_of(^^open_book, ctx)[1];
  return std::meta::extract<range>(std::meta::annotations_of_with_type(m, ^^range)[0]).hi;
}
static_assert(page_hi() == 999);
static_assert(std::meta::enumerators_of(^^sort).size() == 4);

// texts: the default initializer is a constant; format_string checks it against the call's types
constexpr catalog::texts kTexts{};
template <class... A> std::string tr(std::format_string<A...> f, A&&... a) { return std::format(f, std::forward<A>(a)...); }
inline std::string ok() { return tr<int>(kTexts.title, 3); }
consteval std::string_view member_name(std::string_view catalog::texts::* p) {
  template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^catalog::texts, std::meta::access_context::unchecked())))
    if (&[:m:] == p) return std::meta::identifier_of(m);
  return "";
}
static_assert(member_name(&catalog::texts::empty) == "empty");
int main() { return ok().size() == 16 ? 0 : 1; }
