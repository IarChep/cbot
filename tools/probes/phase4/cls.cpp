#include <meta>
#include <string_view>
#include <algorithm>
template<std::size_t N> struct module_tag { char s[N]{}; consteval module_tag(const char (&a)[N]){ std::copy_n(a,N,s);} };
struct [[=module_tag("catalog")]] catalog { int x; };
struct plain {};
template<class T> consteval bool is_module(){ for (auto a : std::meta::annotations_of(^^T)) if (std::meta::has_template_arguments(std::meta::type_of(a)) && std::meta::template_of(std::meta::type_of(a)) == ^^module_tag) return true; return false; }
static_assert(is_module<catalog>() && !is_module<plain>());
template<class T> concept module_type = is_module<T>();
template<module_type... M> struct app {};
app<catalog> ok;
int main(){}
