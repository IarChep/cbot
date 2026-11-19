#include <meta>
struct plain {};
template<class T> consteval void check(){ if (!std::meta::annotations_of(^^T).size()) throw std::meta::exception(u8"module 'plain': no [[=cbot::module]] annotation and no handlers", ^^T); }
consteval { check<plain>(); }
