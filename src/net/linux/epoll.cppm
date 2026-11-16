// shortcut: не собиралось и не тестировалось (нет Linux/WSL на машине разработки), проверить на Linux перед использованием
export module cbot.net.linux;
import std;

// Linux-only glue shared by the epoll loop and the POSIX sockets. Not for application code.
export namespace cbot::net::linux_ {

// epoll_event.data.ptr points at a waiter; nullptr marks the loop's eventfd.
// `fired` stops a timeout and a readiness event from both resuming the coroutine.
struct waiter {
  std::coroutine_handle<> h;
  bool fired = false;
};

}  // namespace cbot::net::linux_
