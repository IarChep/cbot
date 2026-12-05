// The core: tasks, the event loop, timers, the blocking pool and synchronisation.
export module cbot.core;
import std;
export import cbot.core.task;
export import cbot.core.loop;
export import cbot.core.sync;
export import cbot.core.scope;
export import cbot.core.gen;
export import cbot.core.shard;
export import cbot.core.callback;

export namespace cbot {

// A string as a template argument: storage::role<"cache">, c.db<"cache", P>().
template <std::size_t N>
struct fixed_name {
  char s[N]{};
  consteval fixed_name(const char (&a)[N]) {
    for (std::size_t i = 0; i < N; ++i) s[i] = a[i];
  }
  constexpr std::string_view view() const noexcept { return {s, N - 1}; }
};

}  // namespace cbot
