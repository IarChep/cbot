module;
#include "win32.h"
export module cbot.net.win;
import std;

// Windows-only glue shared by the IOCP loop and the WinSock sockets. Not for application code.
export namespace cbot::net::win {

// Every OVERLAPPED we hand to the kernel is the first member of an io_op;
// the loop resumes `h` when the completion arrives.
struct io_op {
  OVERLAPPED ov{};
  std::coroutine_handle<> h;
};

inline constexpr ULONG_PTR key_io = 1;    // completion of an io_op
inline constexpr ULONG_PTR key_wake = 2;  // post(): drain the cross-thread queue

}  // namespace cbot::net::win
