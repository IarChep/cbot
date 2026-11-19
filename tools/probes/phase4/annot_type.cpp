#include <meta>
struct range{int lo,hi;};
struct S{ [[=range{0,100}]] int a; };
consteval int f(){ auto m = std::meta::nonstatic_data_members_of(^^S, std::meta::access_context::unchecked())[0]; return std::meta::extract<range>(std::meta::annotations_of_with_type(m, ^^range)[0]).hi; }
static_assert(f()==100);
