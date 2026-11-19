#include <meta>
#include <cstdio>
#include <string_view>
#include <algorithm>
template<std::size_t N> struct fstr { char s[N]{}; consteval fstr(const char (&a)[N]){ std::copy_n(a,N,s);} constexpr std::string_view view() const { return {s,N-1}; } };
template<std::size_t N> struct cmd { fstr<N> name; consteval cmd(const char (&a)[N]):name(a){} };
struct ctx{};
struct M { [[=cmd("start")]] void start(ctx&){ std::puts("start"); } [[=cmd("help")]] void help(ctx&){ std::puts("help"); } void other(){} };
consteval bool is_cmd(std::meta::info a){ return std::meta::has_template_arguments(std::meta::type_of(a)) && std::meta::template_of(std::meta::type_of(a)) == ^^cmd; }
template<class Mod> consteval auto handlers(){ std::vector<std::meta::info> v; for(auto f: std::meta::members_of(^^Mod, std::meta::access_context::unchecked())) if(std::meta::is_function(f)) for (auto a : std::meta::annotations_of(f)) if (is_cmd(a)) v.push_back(f); return std::define_static_array(v); }
template<class Mod> consteval auto ann(std::meta::info f){ for (auto a : std::meta::annotations_of(f)) if (is_cmd(a)) return a; throw 0; }
template<class Mod> void call(Mod& m, ctx& c, std::string_view name){
  template for (constexpr auto f : handlers<Mod>()) {
    constexpr auto a = [:std::meta::constant_of(ann<Mod>(f)):];
    if (name == a.name.view()) { (m.[:f:])(c); return; }
  }
}
int main(){ M m; ctx c; call(m,c,"help"); call(m,c,"start"); }
