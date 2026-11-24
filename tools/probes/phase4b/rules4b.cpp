// Plan 4b task 8 probe: metafunctions for module rules (GCC 16.2).
#include <meta>
#include <string>
#include <algorithm>
namespace cb {
template <std::size_t N> struct fixed_string { char v[N]{}; consteval fixed_string(const char (&s)[N]) { std::copy_n(s, N, v); } };
template <std::size_t N> struct module_t { fixed_string<N> name; };
template <std::size_t N> consteval module_t<N> module(const char (&n)[N]) { return {n}; }
struct context {};
template <class T = void> struct task {};
}
struct [[=cb::module("catalog")]] catalog {
  struct config { int page = 10; };
  catalog(int);
  catalog(const catalog&) = default;
  cb::task<> open(cb::context&);
  static int counter;              // mutable static: forbidden
  static constexpr int k = 3;      // fine
  cb::task<> start();
 private:
  void hidden(cb::context&);
};
consteval int count(auto pred) {
  int n = 0;
  for (auto m : std::meta::members_of(^^catalog, std::meta::access_context::unchecked())) if (pred(m)) ++n;
  return n;
}
static_assert(!std::meta::annotations_of(^^catalog).empty());
static_assert(count([](std::meta::info m) { return std::meta::is_constructor(m) && !std::meta::is_copy_constructor(m) && !std::meta::is_move_constructor(m); }) == 1);
static_assert(count([](std::meta::info m) { return std::meta::is_variable(m) && std::meta::is_static_member(m) && !std::meta::is_const_type(std::meta::type_of(m)); }) == 1);
static_assert(std::meta::is_public(^^catalog::open) && !std::meta::is_public(^^catalog::hidden));
static_assert(std::meta::return_type_of(^^catalog::open) == ^^cb::task<>);
static_assert(std::meta::type_of(std::meta::parameters_of(^^catalog::open)[0]) == ^^cb::context&);
static_assert(std::meta::is_aggregate_type(^^catalog::config));
static_assert(std::meta::identifier_of(std::meta::parent_of(^^catalog::config)) == "catalog");
int main() {}
