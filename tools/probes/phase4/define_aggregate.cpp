#include <meta>
struct X; consteval { std::meta::define_aggregate(^^X, {std::meta::data_member_spec(^^int,{.name="a"})}); } X x{1};
