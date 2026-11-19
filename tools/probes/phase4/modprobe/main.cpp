#include <meta>
#include <cstdio>
#include <string_view>
import api;
import catalog;
template <class M> consteval auto methods() {
  std::vector<std::meta::info> v;
  for (auto f : std::meta::members_of(^^M, std::meta::access_context::unchecked()))
    if (std::meta::is_function(f) && !std::meta::annotations_of(f).empty()) v.push_back(f);
  return std::define_static_array(v);
}
consteval bool is_cmd(std::meta::info a) { auto t = std::meta::type_of(a); return std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^on::command; }
template <class M> void dispatch_command(M& m, context& c) {
  template for (constexpr auto f : methods<M>()) {
    template for (constexpr auto a : std::define_static_array(std::meta::annotations_of(f))) {
      if constexpr (is_cmd(a)) {
        constexpr auto cmd = [:std::meta::constant_of(a):];
        if (c.text == cmd.view()) { auto t = (m.[:f:])(c); t.run(); return; }
      }
    }
  }
}
template <class M, class T> void dispatch_button(M& m, context& c, T data) {
  template for (constexpr auto f : methods<M>()) {
    if constexpr (std::meta::parameters_of(f).size() == 2) {
      if constexpr (std::meta::remove_cvref(std::meta::type_of(std::meta::parameters_of(f)[1])) == ^^T) { auto t = (m.[:f:])(c, data); t.run(); return; }
    }
  }
}
int main() {
  catalog m; context c{"catalog"};
  dispatch_command(m, c); std::printf("command -> %d\n", c.out);
  dispatch_button(m, c, open_book{42}); std::printf("button -> %d opened=%d\n", c.out, m.opened);
  return !(c.out == 42 && m.opened == 1);
}
