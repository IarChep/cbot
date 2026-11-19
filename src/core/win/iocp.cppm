module;
#include "win32.h"
export module cbot.core.win;
import std;

// Windows-only glue shared by the IOCP loop and the WinSock sockets. Not for application code.
export namespace cbot::win {

// Every OVERLAPPED we hand to the kernel is the first member of an io_op;
// the loop resumes `h` when the completion arrives.
struct io_op {
  OVERLAPPED ov{};
  std::coroutine_handle<> h;
  bool dequeued = false;  // the loop took the completion and queued `h`
};

// Operations whose awaiting frame was destroyed in flight: the loop drops their completion packet.
inline thread_local std::unordered_set<OVERLAPPED*> abandoned_ops;

inline constexpr ULONG_PTR key_io = 1;    // completion of an io_op
inline constexpr ULONG_PTR key_wake = 2;  // post(): drain the cross-thread queue

}  // namespace cbot::win
