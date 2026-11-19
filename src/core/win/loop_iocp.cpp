module;
#include "win32.h"
module cbot.core.loop;
import std;
import cbot.core.win;

namespace cbot {

void event_loop::open_platform() {
  native_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
  if (!native_) throw std::system_error(int(GetLastError()), std::system_category(), "CreateIoCompletionPort");
}

void event_loop::close_platform() { CloseHandle(native_); }

namespace {
std::atomic<event_loop*> g_interrupt_target{nullptr};

BOOL WINAPI on_console_ctrl(DWORD) {
  if (auto* loop = g_interrupt_target.load()) {
    loop->interrupt();  // runs on a system thread; interrupt() only posts to the IOCP
    return TRUE;
  }
  return FALSE;
}
}  // namespace

void event_loop::stop_on_interrupt() {
  g_interrupt_target.store(this);
  SetConsoleCtrlHandler(&on_console_ctrl, TRUE);
}

void event_loop::wake_platform() {
  PostQueuedCompletionStatus(native_, 0, win::key_wake, nullptr);
}

void event_loop::wait_platform(std::chrono::milliseconds timeout) {
  OVERLAPPED_ENTRY entries[64];
  ULONG n = 0;
  DWORD ms = timeout.count() < 0 ? INFINITE : DWORD(timeout.count());
  if (!GetQueuedCompletionStatusEx(native_, entries, 64, &n, ms, FALSE)) {
    if (GetLastError() == WAIT_TIMEOUT) return;
    throw std::system_error(int(GetLastError()), std::system_category(), "GetQueuedCompletionStatusEx");
  }
  for (ULONG i = 0; i < n; ++i) {
    if (entries[i].lpCompletionKey == win::key_io && entries[i].lpOverlapped) {
      if (win::abandoned_ops.erase(entries[i].lpOverlapped)) continue;  // its frame is gone
      auto* op = reinterpret_cast<win::io_op*>(entries[i].lpOverlapped);
      op->dequeued = true;
      ready_.push_back(op->h);
    }
    // key_wake: nothing to do, drain_posted() runs right after
  }
}

namespace detail {

void pin_current_thread(std::size_t cpu) noexcept {
  SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR(1) << (cpu % (8 * sizeof(DWORD_PTR))));
}

}  // namespace detail

}  // namespace cbot
