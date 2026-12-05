// P1 (plan 4e, decision 4): a member function pointer is not shard_transferable, but a struct holding
// one and marked [[=cbot::shard_safe{}]] is, and on_shard carries it from shard 1 to shard 0.
import std;
import cbot.core;
using namespace cbot;

struct visits {
  int n = 0;
  int hit(int d) { return n += d; }
};
template <class S, class R, class... A>
struct [[=cbot::shard_safe{}]] method_ref {
  R (S::*m)(A...);
};
using ref_t = method_ref<visits, int, int>;
static_assert(!shard_transferable<int (visits::*)(int)>, "a member pointer alone is rejected");
static_assert(shard_transferable<ref_t>, "a shard_safe struct holding one passes");

thread_local visits* t_v = nullptr;
int on_owner(ref_t f, int d) { return (t_v->*f.m)(d); }

int main() {
  std::atomic<int> ready{0}, done{0};
  int got = 0;
  std::thread::id owner_thread, ran_on;
  shards rt({.threads = 2});
  rt.run<void>([&](std::size_t i) -> task<void> {
    visits v;
    if (i == 0) {
      t_v = &v;
      owner_thread = std::this_thread::get_id();
    }
    ready.fetch_add(1);
    while (ready.load() < 2) co_await sleep(std::chrono::milliseconds(1));
    if (i == 1) {
      ref_t f{&visits::hit};
      got = co_await on_shard(0, [](ref_t r, int d) { return on_owner(r, d); }, f, 5);
      done.store(1);
    } else {
      while (!done.load()) co_await sleep(std::chrono::milliseconds(1));
      ran_on = v.n == 5 ? std::this_thread::get_id() : std::thread::id();
    }
  });
  bool ok = got == 5 && ran_on == owner_thread;
  std::println("on_shard(0) with a shard_safe method_ref: result {}, ran on the owner's thread: {}", got, ran_on == owner_thread);
  return ok ? 0 : 1;
}
