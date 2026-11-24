// Probe: c.tr(&texts::field, args...) — the spec I.2 spelling — with the format checked at compile
// time, as std::format_string does: a consteval constructor of the key parameter.
//   g++ -std=c++26 -freflection trform.cpp -o /tmp/trform && /tmp/trform     (works)
//   g++ -std=c++26 -freflection -DBAD trform.cpp                            (error: the text needs an argument)
#include <format>
#include <meta>
#include <print>
#include <string>
#include <string_view>
#include <type_traits>

template <class... Args>
struct text_ref {
  std::string_view key;   // "<texts type>.<field>"
  std::string_view text;  // the default text
  template <class T>
  consteval text_ref(std::string_view T::* p) {
    constexpr auto ctx = std::meta::access_context::unchecked();
    template for (constexpr auto f : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx)))
      if (&[:f:] == p) key = std::define_static_string(std::string(std::meta::identifier_of(^^T)) + "." +
                                                       std::string(std::meta::identifier_of(f)));
    text = T{}.*p;
    (void)std::format_string<Args...>(text);  // ill-formed call if the text does not take Args
  }
};

struct texts {
  std::string_view title = "Catalog: {} books";
  std::string_view empty = "Nothing found";
};

template <class... Args>
std::string tr(text_ref<std::type_identity_t<Args>...> k, Args&&... args) {
  return std::vformat(k.text, std::make_format_args(args...)) + "  [" + std::string(k.key) + "]";
}

int main() {
  std::println("{}", tr(&texts::title, 12));
  std::println("{}", tr(&texts::empty));
#ifdef BAD  // must not compile: the text takes one argument (as with std::format, a consteval
  tr(&texts::title);  // failure is not visible to requires: check with -DBAD)
#endif
}
