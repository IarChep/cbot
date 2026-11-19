#include <meta>
#include <ranges>
#include <cstdio>
struct ctx{}; struct open_book{int id;};
struct M { int on_book(ctx&, open_book b){ return b.id; } };
int main(){
  constexpr auto fn = std::define_static_array(std::meta::members_of(^^M, std::meta::access_context::unchecked()) | std::views::filter(std::meta::is_function) | std::ranges::to<std::vector>())[0];
  constexpr auto p = std::define_static_array(std::meta::parameters_of(fn));
  static_assert(p.size()==2);
  using T = [:std::meta::remove_cvref(std::meta::type_of(p[1])):];
  M m; ctx c; std::printf("%d %s\n", (m.[:fn:])(c, T{42}), std::meta::identifier_of(fn).data());
}
