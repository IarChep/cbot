module;
#include <string_view>
#include <algorithm>
#include <cstddef>
export module tags;
export namespace cbot {
template <std::size_t N> struct module { char s[N]{}; consteval module(const char (&a)[N]) { std::copy_n(a, N, s); } constexpr std::string_view view() const { return {s, N - 1}; } };
struct entity {};
}
