#include <meta>
#include <ranges>
#include <cstdio>
struct users {}; struct api {};
struct catalog { catalog(users&, const api&) {} };
consteval std::meta::info ctor_of(std::meta::info t) {
  for (auto m : std::meta::members_of(t, std::meta::access_context::unchecked()))
    if (std::meta::is_constructor(m) && !std::meta::is_copy_constructor(m) && !std::meta::is_move_constructor(m)) return m;
  throw std::meta::exception(u8"no ctor", t);
}
int main() {
  constexpr auto ps = std::define_static_array(std::meta::parameters_of(ctor_of(^^catalog)));
  static_assert(ps.size() == 2);
  static_assert(std::meta::remove_cvref(std::meta::type_of(ps[0])) == ^^users);
  // closure captures: can reflection see a by-reference capture?
  int x = 1; auto byref = [&x] { return x; }; auto byval = [x] { return x; };
  constexpr auto nr = std::meta::nonstatic_data_members_of(^^decltype(byref), std::meta::access_context::unchecked()).size();
  constexpr bool ref0 = nr ? std::meta::is_reference_type(std::meta::type_of(std::meta::nonstatic_data_members_of(^^decltype(byref), std::meta::access_context::unchecked())[0])) : false;
  constexpr auto nv = std::meta::nonstatic_data_members_of(^^decltype(byval), std::meta::access_context::unchecked()).size();
  std::printf("ctor params ok; closure byref members=%zu ref=%d byval members=%zu\n", nr, ref0, nv);
}
