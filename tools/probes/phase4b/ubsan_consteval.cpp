// Which consteval string operations stop being constant under -fsanitize=undefined (GCC 16.2)?
#include <meta>
#include <string>
#include <string_view>
struct named { const char* p; };
consteval named make(std::string_view s) { return {std::define_static_string(s)}; }
constexpr named n = make("catalog");
consteval std::size_t a() { return std::string(n.p).size(); }                       // string(const char*) from define_static_string
consteval std::size_t b() { return std::string(std::string_view(n.p)).size(); }     // string(string_view)
consteval std::size_t c() { std::string r; for (char ch : std::string_view(n.p)) r += ch; return r.size(); }
consteval std::size_t d() { return ("lit: " + std::string("x")).size(); }            // literal + string
consteval std::size_t e() { return std::string("literal").size(); }                  // string(literal)
#ifdef A
static_assert(a() == 7);
#endif
#ifdef B
static_assert(b() == 7);
#endif
static_assert(c() == 7);
#ifdef D
static_assert(d() == 6);
#endif
#ifdef E
static_assert(e() == 7);
#endif
int main() {}
