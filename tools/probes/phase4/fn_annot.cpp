#include <meta>
struct cmd{const char* n;};
struct M{ [[=cmd{"start"}]] void start(); };
consteval int f(){ int n=0; for(auto m: std::meta::members_of(^^M, std::meta::access_context::unchecked())) if(std::meta::is_function(m)) n+=std::meta::annotations_of(m).size(); return n;}
static_assert(f()==1);
