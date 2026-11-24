module;
#include <pthread.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
module cbot.core.loop;
import std;
import cbot.core.linux;

namespace cbot {

namespace {
int epfd(void* native) { return int(reinterpret_cast<std::intptr_t>(native)); }
}  // namespace

void event_loop::open_platform() {
  int ep = epoll_create1(EPOLL_CLOEXEC);
  if (ep < 0) throw std::system_error(errno, std::system_category(), "epoll_create1");
  int ev = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (ev < 0) {
    ::close(ep);
    throw std::system_error(errno, std::system_category(), "eventfd");
  }
  // Edge-triggered, as mio's waker: every write() is a new edge, so the loop never reads the eventfd
  // on a wake-up (one system call fewer per wake). It is read only when its counter is full.
  epoll_event e{};
  e.events = EPOLLIN | EPOLLET;
  e.data.ptr = nullptr;
  if (epoll_ctl(ep, EPOLL_CTL_ADD, ev, &e) != 0) {
    ::close(ev);
    ::close(ep);
    throw std::system_error(errno, std::system_category(), "epoll_ctl(eventfd)");
  }
  native_ = reinterpret_cast<void*>(std::intptr_t(ep));
  wake_fd_ = ev;
}

void event_loop::close_platform() {
  ::close(int(wake_fd_));
  ::close(epfd(native_));
}

namespace {
std::atomic<event_loop*> g_interrupt_target{nullptr};
void on_signal(int) {
  if (auto* loop = g_interrupt_target.load()) loop->interrupt();  // atomic store + write(): signal-safe
}
}  // namespace

void event_loop::stop_on_interrupt() {
  g_interrupt_target.store(this);
  struct sigaction sa{};
  sa.sa_handler = &on_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);
}

// Any thread, and the signal handler (write and read are async-signal-safe).
void event_loop::wake_platform() {
  std::uint64_t one = 1;
  if (::write(int(wake_fd_), &one, sizeof one) < 0 && errno == EAGAIN) {  // counter full: reset it, wake again
    std::uint64_t v;
    [[maybe_unused]] auto r = ::read(int(wake_fd_), &v, sizeof v);
    [[maybe_unused]] auto w = ::write(int(wake_fd_), &one, sizeof one);
  }
}

void event_loop::wait_platform(std::chrono::milliseconds timeout) {
  epoll_event events[64];
  int n = epoll_wait(epfd(native_), events, 64, int(timeout.count()));
  if (n < 0) {
    if (errno == EINTR) return;
    throw std::system_error(errno, std::system_category(), "epoll_wait");
  }
  for (int i = 0; i < n; ++i) {
    if (!events[i].data.ptr) continue;  // the eventfd: edge-triggered, nothing to read
    auto* w = static_cast<linux_::waiter*>(events[i].data.ptr);
    if (w->fired) continue;
    w->fired = true;
    w->revents = events[i].events;
    ready_.push_back(w->h);
  }
}

namespace detail {

void pin_current_thread(std::size_t cpu) noexcept {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu % CPU_SETSIZE, &set);
  pthread_setaffinity_np(pthread_self(), sizeof set, &set);
}

}  // namespace detail

}  // namespace cbot
