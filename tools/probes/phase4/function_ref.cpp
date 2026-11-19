#include <functional>
int g(std::function_ref<int(int)> f){return f(1);}
