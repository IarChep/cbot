// P2: a thread_local variable template with module linkage, read by exported inline functions.
module;
#include <thread>
export module a;
template <class S> inline thread_local S* t_service = nullptr;  // not exported
export template <class S> inline S* service_ptr() noexcept { return t_service<S>; }
export template <class S> inline void set_service(S* p) noexcept { t_service<S> = p; }
