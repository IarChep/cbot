// Can an annotation carry a const char* made by define_static_string and be read from an info?
#include <meta>
#include <string_view>
struct module_t { const char* name; };
consteval module_t module(std::string_view n) { return {std::define_static_string(n)}; }
struct [[=module("catalog")]] catalog {};
consteval std::string_view name_of(std::meta::info c) {
  for (auto a : std::meta::annotations_of(c))
    if (std::meta::type_of(a) == ^^const module_t || std::meta::type_of(a) == ^^module_t)
      return std::meta::extract<module_t>(a).name;
  return "";
}
static_assert(name_of(^^catalog) == "catalog");
int main() {}
