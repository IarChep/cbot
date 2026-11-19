#include <functional>
std::copyable_function<int(int)> f = [](int x){ return x; };
int main(){ auto g = f; return g(0); }
