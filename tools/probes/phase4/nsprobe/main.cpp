#include <meta>
#include <cstdio>
#include <vector>
#include <algorithm>
#include <string_view>
import tags;
import shop.catalog;
import shop.admin;
namespace extra { struct [[=cbot::module("extra")]] tools {}; }
consteval bool is_module(std::meta::info c) {
  for (auto a : std::meta::annotations_of(c)) { auto t = std::meta::type_of(a); if (std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^cbot::module) return true; }
  return false;
}
consteval void collect(std::meta::info r, std::vector<std::meta::info>& out) {
  if (std::meta::is_type(r)) { if (is_module(r)) out.push_back(r); else throw std::meta::exception(u8"not a module", r); return; }
  for (auto m : std::meta::members_of(r, std::meta::access_context::unchecked())) {
    if (std::meta::is_namespace(m)) collect(m, out);
    else if (std::meta::is_type(m) && std::meta::is_class_type(m) && is_module(m)) out.push_back(m);
  }
}
template <std::meta::info... Roots> struct app {
  static consteval auto modules() {
    std::vector<std::meta::info> v; (collect(Roots, v), ...);
    std::ranges::sort(v, {}, [](std::meta::info m) { return std::meta::display_string_of(m); });  // deterministic order
    return std::define_static_array(v);
  }
  void list() { template for (constexpr auto m : modules()) std::printf("module %s\n", std::meta::identifier_of(m).data()); }
};
int main() { app<^^shop, ^^extra::tools> b; b.list(); }
