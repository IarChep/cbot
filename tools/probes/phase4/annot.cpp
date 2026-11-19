#include <meta>
struct range{int lo,hi;};
struct S{ [[=range{0,100}]] int a; };
consteval int f(){ auto m = std::meta::nonstatic_data_members_of(^^S, std::meta::access_context::unchecked())[0]; return std::meta::annotations_of(m).size(); }
static_assert(f()==1);
