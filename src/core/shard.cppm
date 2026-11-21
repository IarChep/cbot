// Shards: N threads with one event_loop each; a chat is pinned to one shard, so shard state is
// touched by one thread only (spec phase 4, part B).
export module cbot.core.shard;
import std;
export import cbot.core.sync;

export namespace cbot {

// splitmix64 finaliser: consecutive ids (chat ids are) spread evenly over shards.
constexpr std::uint64_t mix(std::uint64_t x) noexcept {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}
constexpr std::size_t shard_of(std::int64_t key, std::size_t n) noexcept {
  return std::size_t(mix(std::uint64_t(key)) % n);
}

// The calling thread's shard: 0 and 1 outside shards::run().
std::size_t shard_id() noexcept;
std::size_t shard_count() noexcept;

// Annotation for types whose values must stay on their shard: [[=cbot::shard_local{}]].
struct shard_local {};

// Annotation for a type that is safe to share between shards by itself (atomics, a mutex inside):
// [[=cbot::shard_safe{}]] lets it through shard_transferable without looking at its fields. The
// user vouches for it (Swift's @unchecked Sendable, Rust's unsafe impl Send + Sync).
struct shard_safe {};

// Annotation for the field that picks a value's shard (a persistent job's chat, ...):
//   struct reminder { [[=cbot::shard_key{}]] std::int64_t chat; std::string text; };
struct shard_key {};

struct shard_options {
  std::size_t threads = 0;  // 0: std::thread::hardware_concurrency()
  bool pin = false;         // pin shard i to CPU i
  std::size_t blocking_threads = 0;  // the one offload pool of all shards; 0: max(2, hardware_concurrency)
  std::chrono::microseconds idle_poll{20};  // a shard polls its inbox this long before it sleeps
  // On stop, how long a shard waits for its tasks to end before it destroys the rest (while every
  // shard still serves its inbox, so a handle destroyed then still reaches its home shard).
  std::chrono::milliseconds drain_timeout{5000};
};

class shards {
 public:
  explicit shards(shard_options o = {});
  ~shards();
  shards(const shards&) = delete;
  shards& operator=(const shards&) = delete;

  std::size_t size() const noexcept { return n_; }

  // Runs f(i) on every shard i, each on its own thread with its own event_loop; shard 0 is the
  // calling thread (which must not have a loop yet). Returns once every f(i) has finished and every
  // shard has cancelled and drained its remaining tasks: shard 0's result, or the first failure in
  // shard order. A stopped body counts as a cancelled failure; after stop(), a value run throws
  // cancelled.
  template <class T>
  T run(std::function<task<T>(std::size_t)> f);

  // Any thread: cancel every shard's tasks; run() then returns.
  void stop() noexcept;

  // A shard thread of this runtime: run `fn` on shard `to`'s loop thread. FIFO per (from, to).
  void send(std::size_t to, std::move_only_function<void()> fn);

  // The runtime the calling thread is a shard of, or nullptr.
  static shards* current() noexcept;

 private:
  using body_fn = std::function<task<void>(std::size_t)>;
  void run_all(body_fn body);
  void shard_main(std::size_t i, body_fn& body, std::exception_ptr& err, std::latch& ready, std::barrier<>& sync);
  task<void> runner(std::size_t i, body_fn& body, std::exception_ptr& err, event& finished);

  std::size_t n_;
  bool pin_;
  std::chrono::microseconds idle_poll_;
  std::chrono::milliseconds drain_timeout_;
  blocking_pool pool_;  // outlives every shard's loop (spec B.4: one pool)
  std::vector<std::unique_ptr<detail::spsc_queue>> q_;  // q_[from * n_ + to]; none for from == to
  std::vector<std::atomic<event_loop*>> loops_;          // set while shard i's loop may take wake-ups
  std::vector<event*> finished_;                         // shard i's "everyone is done" event
  std::mutex loops_mtx_;                                 // stop() against loop teardown
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> failed_{false};                      // a shard could not start its loop
  std::atomic<std::size_t> drained_{0};
  std::size_t done_ = 0;                                 // shard 0's thread only
};

}  // namespace cbot

namespace cbot::detail {

template <class T>
task<void> store_result(task<T> t, std::optional<T>& out) {
  out.emplace(co_await std::move(t));
}

template <class T>
task<void> discard_result(task<T> t) {
  co_await std::move(t);
}

}  // namespace cbot::detail

export namespace cbot {

template <class T>
T shards::run(std::function<task<T>(std::size_t)> f) {
  if constexpr (std::is_void_v<T>) {
    run_all([&](std::size_t i) { return detail::discard_result(f(i)); });
  } else {
    std::optional<T> out;
    run_all([&](std::size_t i) { return i == 0 ? detail::store_result(f(0), out) : detail::discard_result(f(i)); });
    if (!out) throw cancelled{};  // stopped before shard 0 produced its result
    return std::move(*out);
  }
}

}  // namespace cbot

// ---- moving work between shards ---------------------------------------------------------------
//
// What crosses shards, and how (spec B.3a):
// - an owning value (std::string, std::vector, structs of them): moved; shard_transferable<T>;
// - std::string_view / std::span<const T> arguments: copied, the callee sees a view of the copy;
// - a shared immutable value: freeze(std::move(v)) -> frozen<T>, read by every shard at once;
// - an object that must stay home (a socket, a driver handle): foreign<P>, with() runs fn there;
// - a value every shard updates: shared<T> (a mutex; synchronous functions only);
// - a type that synchronises itself: [[=cbot::shard_safe{}]], the user vouches for it.

namespace cbot::detail {

// Standard owning types that are judged by their type arguments (the field walk does not work for
// them: std::string holds a raw pointer, std::vector keeps its fields in a base class). ^^ cannot
// name templates the std module re-exports with using-declarations: take each one from a sample
// specialization instead.
consteval std::vector<std::meta::info> owning_by_arguments() {
  using namespace std::meta;
  return {
      template_of(dealias(^^std::string)),
      template_of(dealias(^^std::vector<int>)),
      template_of(dealias(^^std::deque<int>)),
      template_of(dealias(^^std::list<int>)),
      template_of(dealias(^^std::array<int, 1>)),
      template_of(dealias(^^std::optional<int>)),
      template_of(dealias(^^std::variant<int>)),
      template_of(dealias(^^std::tuple<int>)),
      template_of(dealias(^^std::pair<int, int>)),
      template_of(dealias(^^std::map<int, int>)),
      template_of(dealias(^^std::multimap<int, int>)),
      template_of(dealias(^^std::set<int>)),
      template_of(dealias(^^std::multiset<int>)),
      template_of(dealias(^^std::unordered_map<int, int>)),
      template_of(dealias(^^std::unordered_multimap<int, int>)),
      template_of(dealias(^^std::unordered_set<int>)),
      template_of(dealias(^^std::unordered_multiset<int>)),
      template_of(dealias(^^std::unique_ptr<int>)),
      template_of(dealias(^^std::chrono::seconds)),
      template_of(dealias(^^std::chrono::steady_clock::time_point))};
}

// Why a value of type `t` may not move to another shard ("" if it may). Standard owning wrappers
// are judged by their type arguments, other classes field by field (bases too, private included).
consteval std::string shard_offender(std::meta::info t, std::vector<std::meta::info>& seen) {
  using namespace std::meta;
  t = dealias(remove_cv(t));
  auto name = [&] { return std::string(display_string_of(t)); };
  if (is_reference_type(t)) return name() + " is a reference";
  if (is_pointer_type(t) || is_member_pointer_type(t)) return name() + " is a pointer";
  if (is_arithmetic_type(t) || is_enum_type(t)) return "";
  if (is_array_type(t)) return shard_offender(remove_all_extents(t), seen);
  if (!is_class_type(t) && !is_union_type(t)) return name() + " is not a value type";
  for (auto s : seen)
    if (s == t) return "";  // recursive type (node with unique_ptr<node>): judged where it started
  if (!is_complete_type(t)) return name() + " is incomplete";
  if (!annotations_of_with_type(t, ^^cbot::shard_safe).empty()) return "";  // vouched for: fields not checked
  if (!annotations_of_with_type(t, ^^cbot::shard_local).empty()) return name() + " is [[=cbot::shard_local]]";
  // ^^ cannot name templates the std module re-exports with using-declarations: take each one
  // from a sample specialization instead.
  static constexpr auto not_owning = std::array{
      template_of(dealias(^^std::string_view)), template_of(dealias(^^std::span<int>)),
      template_of(dealias(^^std::reference_wrapper<int>)), template_of(dealias(^^std::shared_ptr<int>)),
      template_of(dealias(^^std::weak_ptr<int>))};

  if (has_template_arguments(t))
    for (auto w : not_owning)
      if (template_of(t) == w) return name() + " does not own its data";
  seen.push_back(t);
  if (has_template_arguments(t))
    for (auto w : owning_by_arguments())
      if (template_of(t) == w) {
        for (auto a : template_arguments_of(t))
          if (is_type(a))
            if (auto e = shard_offender(a, seen); !e.empty()) return e;
        return "";
      }
  auto ctx = access_context::unchecked();
  for (auto b : bases_of(t, ctx))
    if (auto e = shard_offender(type_of(b), seen); !e.empty()) return e;
  for (auto m : nonstatic_data_members_of(t, ctx))
    if (auto e = shard_offender(type_of(m), seen); !e.empty())
      return name() + "::" + std::string(identifier_of(m)) + ": " + e;
  return "";
}

consteval std::string shard_offender(std::meta::info t) {
  std::vector<std::meta::info> seen;
  return shard_offender(t, seen);
}

// Why a value of type `t` may not be frozen, that is shared by every shard read-only for good (""
// if it may): nothing inside can change through a const object, and nothing inside is reachable
// by anyone else. Rules (Pony val, Dart deeply immutable, spec research part 3):
// - no mutable members, pointers, references, views, shard_local types, function wrappers;
// - no std::shared_ptr, not even of const U: another owner may hold the object as shared_ptr<U>;
//   share inside a frozen value with a nested frozen<U> instead;
// - std::unique_ptr<const U> only, U freezable, and U final or not polymorphic (an heir behind the
//   pointer could add mutable state); T itself and fields held by value may be polymorphic, since
//   freeze builds an object of exactly that type;
// - standard containers are judged by their type arguments ([res.on.data.races]: concurrent calls of
//   their const members are not data races);
// - [[=cbot::shard_safe]] types (frozen<U> among them) are taken as they are.
consteval std::string freeze_offender(std::meta::info t, std::vector<std::meta::info>& seen) {
  using namespace std::meta;
  t = dealias(remove_cv(t));
  auto name = [&] { return std::string(display_string_of(t)); };
  if (is_reference_type(t)) return name() + " is a reference";
  if (is_pointer_type(t) || is_member_pointer_type(t)) return name() + " is a pointer";
  if (is_arithmetic_type(t) || is_enum_type(t)) return "";
  if (is_array_type(t)) return freeze_offender(remove_all_extents(t), seen);
  if (!is_class_type(t) && !is_union_type(t)) return name() + " is not a value type";
  for (auto s : seen)
    if (s == t) return "";  // recursive type: judged where it started
  if (!is_complete_type(t)) return name() + " is incomplete";
  if (!annotations_of_with_type(t, ^^cbot::shard_safe).empty()) return "";
  if (!annotations_of_with_type(t, ^^cbot::shard_local).empty()) return name() + " is [[=cbot::shard_local]]";
  static constexpr auto not_frozen = std::array{
      template_of(dealias(^^std::string_view)), template_of(dealias(^^std::span<int>)),
      template_of(dealias(^^std::reference_wrapper<int>)), template_of(dealias(^^std::weak_ptr<int>))};
  static constexpr auto calls = std::array{
      template_of(dealias(^^std::function<void()>)), template_of(dealias(^^std::move_only_function<void()>)),
      template_of(dealias(^^std::copyable_function<void()>)), template_of(dealias(^^std::function_ref<void()>))};
  if (has_template_arguments(t)) {
    auto tmpl = template_of(t);
    for (auto w : not_frozen)
      if (tmpl == w) return name() + " does not own its data";
    for (auto w : calls)
      if (tmpl == w) return name() + " is a function wrapper (a call may change what it captured)";
    if (tmpl == template_of(dealias(^^std::shared_ptr<int>)))
      return name() + " shares an object another owner may change (nest a frozen<U> instead)";
    if (tmpl == template_of(dealias(^^std::unique_ptr<int>))) {
      auto args = template_arguments_of(t);
      auto u = args[0];
      if (!is_const_type(u)) return name() + " points to a mutable object (use std::unique_ptr<const U>)";
      if (is_polymorphic_type(remove_cv(u)) && !is_final_type(remove_cv(u)))
        return name() + " may point to an heir that adds mutable state (make the class final)";
      seen.push_back(t);
      for (auto a : args)
        if (is_type(a))
          if (auto e = freeze_offender(a, seen); !e.empty()) return e;
      return "";
    }
    seen.push_back(t);
    for (auto w : owning_by_arguments())
      if (tmpl == w) {
        for (auto a : template_arguments_of(t))
          if (is_type(a))
            if (auto e = freeze_offender(a, seen); !e.empty()) return e;
        return "";
      }
  } else {
    seen.push_back(t);
  }
  auto ctx = access_context::unchecked();
  for (auto b : bases_of(t, ctx))
    if (auto e = freeze_offender(type_of(b), seen); !e.empty()) return e;
  for (auto m : nonstatic_data_members_of(t, ctx)) {
    if (is_mutable_member(m)) return name() + "::" + std::string(identifier_of(m)) + " is mutable";
    if (auto e = freeze_offender(type_of(m), seen); !e.empty())
      return name() + "::" + std::string(identifier_of(m)) + ": " + e;
  }
  return "";
}

consteval std::string freeze_offender(std::meta::info t) {
  std::vector<std::meta::info> seen;
  return freeze_offender(t, seen);
}

}  // namespace cbot::detail

export namespace cbot {

// A value that may move to another shard: no pointers, references, views, shared ownership or
// [[=cbot::shard_local]] types anywhere inside it.
template <class T>
concept shard_transferable = detail::shard_offender(^^T).empty();

// A value that may be frozen: shared read-only by every shard (see detail::freeze_offender).
template <class T>
concept freezable = detail::freeze_offender(^^T).empty();

// A deeply immutable value shared by every shard (Pony's val): made once by freeze(), then only
// read, from any shard at once. Copying it costs one atomic increment; the last copy destroys the
// value, on whatever shard that is. A slice of a big frozen value keeps the whole value alive.
template <class T>
class [[= shard_safe{}]] frozen {
 public:
  const T& operator*() const noexcept { return *p_; }
  const T* operator->() const noexcept { return p_.get(); }
  const T& get() const noexcept { return *p_; }
  std::size_t use_count() const noexcept { return std::size_t(p_.use_count()); }

 private:
  template <class U>
    requires(!std::is_lvalue_reference_v<U>)
  friend frozen<std::remove_cvref_t<U>> freeze(U&& v);
  explicit frozen(std::shared_ptr<const T> p) noexcept : p_(std::move(p)) {}
  std::shared_ptr<const T> p_;
};

}  // namespace cbot

namespace cbot::detail {

template <class T>
consteval std::string_view freeze_error() {
  return std::define_static_string("freeze: type '" + std::string(std::meta::display_string_of(^^T)) +
                                   "' is not freezable: " + freeze_offender(^^T));
}

}  // namespace cbot::detail

export namespace cbot {

// freeze(std::move(v)): takes the only owner of `v` and makes it immutable for good (an isolated
// value becomes a shared immutable one: MSR's "recover", Pony's iso -> val).
template <class U>
  requires(!std::is_lvalue_reference_v<U>)
frozen<std::remove_cvref_t<U>> freeze(U&& v) {
  using T = std::remove_cvref_t<U>;
  static_assert(freezable<T>, detail::freeze_error<T>());
  return frozen<T>(std::make_shared<const T>(std::move(v)));
}

}  // namespace cbot

namespace cbot::detail {

template <class T>
consteval std::string_view transfer_error(std::string_view what) {
  return std::define_static_string(std::string(what) + " type '" + std::string(std::meta::display_string_of(^^T)) +
                                   "' is not shard_transferable: " + shard_offender(^^T) + " (pass an owning type)");
}

// A view argument travels as an owning copy (std::string_view -> std::string, std::span<const T> ->
// std::vector<T>); the callee gets a view of that copy, which lives in the call's frame until the
// callee returns. Anything else travels as itself.
template <class A>
struct owned {
  using type = A;
  static constexpr bool view = false;
};
template <class C, class Tr>
struct owned<std::basic_string_view<C, Tr>> {
  using type = std::basic_string<C, Tr>;
  static constexpr bool view = true;
};
template <class T, std::size_t E>
struct owned<std::span<const T, E>> {
  using type = std::vector<T>;
  static constexpr bool view = true;
};
template <class A>
using owned_t = typename owned<A>::type;

// The argument as it travels: a view becomes its copy; anything else is handed on as an rvalue, so
// it is moved once, straight into the message (no extra move through a by-value parameter).
template <class A>
decltype(auto) own(A& a) {
  if constexpr (owned<A>::view)
    return owned_t<A>(a.begin(), a.end());
  else
    return std::move(a);  // A&&
}

// How the callee receives an argument: a view of the copy (an lvalue), or the value moved.
template <class A>
decltype(auto) pass(owned_t<A>& o) noexcept {
  if constexpr (owned<A>::view)
    return static_cast<owned_t<A>&>(o);
  else
    return static_cast<owned_t<A>&&>(o);
}

template <class>
inline constexpr bool mutable_span = false;
template <class T, std::size_t E>
inline constexpr bool mutable_span<std::span<T, E>> = !std::is_const_v<T>;

template <class A>
constexpr void require_argument() {
  if constexpr (mutable_span<A>)
    static_assert(false, "on_shard/post_to_shard: the callee could write to a std::span<T> argument and the caller "
                         "would not see it; pass std::span<const T> or an owning type");
  else
    static_assert(shard_transferable<owned_t<A>>, transfer_error<A>("on_shard/post_to_shard: argument"));
}

template <class R>
struct unwrap_task {
  using type = R;
  static constexpr bool is_task = false;
};
template <class T>
struct unwrap_task<task<T>> {
  using type = T;
  static constexpr bool is_task = true;
};

template <class F, class... A>
using shard_call = unwrap_task<std::invoke_result_t<F&, A...>>;

// One on_shard() call. The remote shard fills value/exc/remote_stopped before sending the reply;
// the other flags and the handles belong to the caller's shard only.
template <class R>
struct call_state {
  std::conditional_t<std::is_void_v<R>, bool, std::optional<R>> value{};
  std::exception_ptr exc;
  bool remote_stopped = false;  // the remote call was stopped (its shard is stopping)
  std::coroutine_handle<> h;
  promise_base* p = nullptr;
  bool done = false;
  bool stopped = false;    // the caller was stopped: it is never resumed, the reply is dropped
  bool abandoned = false;  // the caller's frame is gone

  void complete() {  // the reply, on the caller's shard
    if (abandoned || stopped) return;
    if (remote_stopped) {  // a stop on the remote shard stops the caller too
      stopped = true;
      schedule_stopped(p);
      return;
    }
    done = true;
    h.resume();
  }
};

template <class R>
struct call_awaiter {
  std::shared_ptr<call_state<R>> st;
  bool resumed = false;
  stop_registration<call_awaiter> stop;

  explicit call_awaiter(std::shared_ptr<call_state<R>> s) noexcept : st(std::move(s)) {}
  call_awaiter(const call_awaiter&) = delete;
  ~call_awaiter() {
    if (!st->h || resumed || st->stopped) return;  // a frame destroyed while waiting for the reply
    st->abandoned = true;                           // the reply will be dropped
  }
  bool await_ready() const noexcept { return false; }
  template <class P>
  void await_suspend(std::coroutine_handle<P> h) {
    st->h = h;
    st->p = base_of(h);
    if (auto tok = token_of(h); tok.stop_possible()) stop.emplace(tok, stop_hook<call_awaiter>{this});
  }
  void on_stop() noexcept {
    if (st->done || st->stopped) return;
    st->stopped = true;
    schedule_stopped(st->p);
  }
  void await_resume() noexcept {
    resumed = true;
    stop.reset();
  }
};

// The remote half of on_shard() for an F that returns a task: runs it on this shard and sends the
// reply home. It intercepts a stop of F (this shard stopping) and reports it, so the caller is
// stopped as well.
template <class R, class F, class... A>
task<void> serve_call(std::shared_ptr<call_state<R>> st, std::size_t origin, owned_t<A>... args) {
  try {
    if constexpr (std::is_void_v<R>) {
      if (co_await stopped_as_optional(F{}(pass<A>(args)...)))
        st->value = true;
      else
        st->remote_stopped = true;
    } else {
      if (auto v = co_await stopped_as_optional(F{}(pass<A>(args)...)))
        st->value.emplace(std::move(*v));
      else
        st->remote_stopped = true;
    }
  } catch (...) {
    st->exc = std::current_exception();
  }
  shards::current()->send(origin, [st] { st->complete(); });
}

// The remote half of on_shard() for a synchronous F: runs right where the message is taken from
// the inbox, in the order messages from the caller's shard came. So a later message from that shard
// (the delete a destroyed foreign<P> handle sends home) never overtakes it, and no frame is made.
template <class R, class F, class... A>
void serve_now(std::shared_ptr<call_state<R>>& st, std::size_t origin, owned_t<A>&... args) {
  try {
    if constexpr (std::is_void_v<R>) {
      F{}(pass<A>(args)...);
      st->value = true;
    } else {
      st->value.emplace(F{}(pass<A>(args)...));
    }
  } catch (...) {
    st->exc = std::current_exception();
  }
  shards::current()->send(origin, [st = std::move(st)] { st->complete(); });
}

template <class F, class... A>
task<void> run_posted(owned_t<A>... args) {
  if constexpr (shard_call<F, A...>::is_task)
    co_await F{}(pass<A>(args)...);
  else
    F{}(pass<A>(args)...);
}

// on_shard() on the calling shard: the same copies as a remote call, so a view argument behaves
// the same at any shard count.
template <class F, class... A>
auto call_here(F& f, owned_t<A>&... args) {
  return f(pass<A>(args)...);
}

template <class F>
constexpr void require_no_captures() {
  static_assert(std::is_empty_v<F> && std::is_default_constructible_v<F>,
                "on_shard/post_to_shard: the function must not capture anything; pass data as arguments");
}

inline bool runs_here(shards* s, std::size_t n) {
  if (!s || s->size() == 1 || n == shard_id()) {
    if (n >= (s ? s->size() : 1)) throw std::out_of_range(std::format("on_shard: no shard {}", n));
    return true;
  }
  return false;
}

}  // namespace cbot::detail

export namespace cbot {

// An argument on_shard/post_to_shard accept: a shard_transferable value, or a view
// (std::string_view, std::span<const T>) that is copied for the callee. A mutable std::span<T> is not
// accepted: the callee could write to it and the caller would not see it.
template <class A>
concept shard_argument = shard_transferable<detail::owned_t<A>> && !detail::mutable_span<A>;

// Runs f(args...) on shard `n` and resumes the caller on its own shard with the result (f may
// return R or task<R>). f must not capture; args must be shard_argument and are moved (a view is
// copied, and f sees a view of the copy until it returns); R must be shard_transferable.
// Exceptions travel back. A stopped caller is stopped at once; the remote call still runs to its
// end and its reply is dropped. A remote call stopped by its shard stops the caller. Same shard,
// or one shard: a direct call.
template <class F, class... A>
// (contract_assert, not pre: GCC 16 drops a pre() on a template across a module import, see
// lib/tools/probes/phase4/ctrtmpl)
task<typename detail::shard_call<F, A...>::type> on_shard(std::size_t n, F f, A... args) {
  contract_assert(n < shard_count());
  using R = typename detail::shard_call<F, A...>::type;
  detail::require_no_captures<F>();
  (detail::require_argument<A>(), ...);
  if constexpr (!std::is_void_v<R>)
    static_assert(shard_transferable<R>, detail::transfer_error<R>("on_shard: result"));

  auto* s = shards::current();
  if (detail::runs_here(s, n)) {
    if constexpr ((detail::owned<A>::view || ...)) {  // the copies live in this frame until f is done
      std::tuple<detail::owned_t<A>...> own(detail::own<A>(args)...);
      if constexpr (detail::shard_call<F, A...>::is_task)
        co_return co_await std::apply([&](auto&... o) { return detail::call_here<F, A...>(f, o...); }, own);
      else
        co_return std::apply([&](auto&... o) { return detail::call_here<F, A...>(f, o...); }, own);
    } else {  // no views: nothing to keep, and no bigger frame for the common case
      if constexpr (detail::shard_call<F, A...>::is_task)
        co_return co_await f(std::move(args)...);
      else
        co_return f(std::move(args)...);
    }
  }
  auto st = std::make_shared<detail::call_state<R>>();
  auto origin = shard_id();
  s->send(n, [st, origin, ... args = detail::own<A>(args)]() mutable {
    if constexpr (detail::shard_call<F, A...>::is_task)
      spawn(detail::serve_call<R, F, A...>(st, origin, std::move(args)...));
    else
      detail::serve_now<R, F, A...>(st, origin, args...);
  });
  detail::call_awaiter<R> reply(st);
  co_await reply;
  if (st->exc) std::rethrow_exception(st->exc);
  if constexpr (!std::is_void_v<R>) co_return std::move(*st->value);
}

// Runs f(args...) on shard `n` without waiting; its failures are logged there.
template <class F, class... A>
void post_to_shard(std::size_t n, F, A... args) {
  contract_assert(n < shard_count());
  detail::require_no_captures<F>();
  (detail::require_argument<A>(), ...);
  auto* s = shards::current();
  if (detail::runs_here(s, n)) {
    spawn(detail::run_posted<F, A...>(detail::own<A>(args)...));
    return;
  }
  s->send(n, [... args = detail::own<A>(args)]() mutable {
    if constexpr (detail::shard_call<F, A...>::is_task)
      spawn(detail::run_posted<F, A...>(std::move(args)...));
    else
      F{}(detail::pass<A>(args)...);  // synchronous: right here, in message order; a throw is logged by the inbox
  });
}

}  // namespace cbot

export namespace cbot {

// A value shared by every shard, behind a mutex (spec B.6). Access goes through a synchronous
// function, so the lock is never held across a suspension:
//   cbot::shared<stats> st;
//   st.with([](stats& s) { ++s.messages; });
template <class T>
class shared {
 public:
  shared() = default;
  explicit shared(T v) : v_(std::move(v)) {}
  shared(const shared&) = delete;
  shared& operator=(const shared&) = delete;

  template <class F>
  std::invoke_result_t<F, T&> with(F&& f) {
    static_assert(!detail::unwrap_task<std::invoke_result_t<F, T&>>::is_task,
                  "shared<T>::with: the function must be synchronous (no co_await while holding the lock)");
    std::lock_guard lock(m_);
    return std::invoke(std::forward<F>(f), v_);
  }
  T get() const {
    std::lock_guard lock(m_);
    return v_;
  }

 private:
  mutable std::mutex m_;
  T v_{};
};

}  // namespace cbot

// ---- foreign<P>: a handle to an object that stays on its shard -------------------------------

export namespace cbot {

namespace detail {
template <class P>
inline constexpr bool owning_pointer = false;
template <class T, class D>
inline constexpr bool owning_pointer<std::unique_ptr<T, D>> = true;
template <class T>
inline constexpr bool owning_pointer<std::shared_ptr<T>> = true;

template <class P>
inline constexpr bool is_shared_pointer = false;
template <class T>
inline constexpr bool is_shared_pointer<std::shared_ptr<T>> = true;

// fn(T&, args...) returns a value, not a task: with() runs it whole on the object's shard.
template <class F, class T, class... A>
concept synchronous_on = std::invocable<F&, T&, A...> && !unwrap_task<std::invoke_result_t<F&, T&, A...>>::is_task;
}  // namespace detail

// A handle to an object that lives on its home shard (Pony's tag, Seastar's foreign_ptr): the
// handle moves between shards, the object never does. P is std::unique_ptr<T> or std::shared_ptr<T>,
// and T may be anything (a socket, a driver handle, a graph of pointers).
// - get(): the object, on its home shard only (a contract; Seastar checks only in debug builds).
// - with(fn, args...): fn(T&, args...) on the home shard (a direct call at home); fn must not capture
//   and must be synchronous; args and the result must be able to move between shards.
// - Destroyed or assigned away from home: the object goes home and is destroyed there (outside a
//   running shard runtime, where it is).
// - copy() (shared_ptr only): a second handle to the same object, made right here: the count is atomic.
template <class P>
  requires detail::owning_pointer<P>
class [[= shard_safe{}]] foreign {
 public:
  using element_type = typename P::element_type;

  explicit foreign(P p) noexcept : p_(std::move(p)), home_(shard_id()) {}
  foreign(foreign&& o) noexcept : p_(std::move(o.p_)), home_(o.home_) {}
  foreign& operator=(foreign&& o) noexcept {
    if (this != &o) {
      send_home(std::move(p_), home_);
      p_ = std::move(o.p_);
      home_ = o.home_;
    }
    return *this;
  }
  ~foreign() { send_home(std::move(p_), home_); }

  std::size_t home() const noexcept { return home_; }
  explicit operator bool() const noexcept { return bool(p_); }
  element_type& get() const {
    contract_assert(home_ == shard_id());  // at home only (not pre(): see on_shard)
    return *p_;
  }

  template <class F, class... A>
    requires detail::synchronous_on<F, element_type, A...>
  task<std::invoke_result_t<F&, element_type&, A...>> with(F fn, A... args) const {
    using R = std::invoke_result_t<F&, element_type&, A...>;
    detail::require_no_captures<F>();
    (detail::require_argument<A>(), ...);
    if constexpr (!std::is_void_v<R>)
      static_assert(shard_transferable<R>, detail::transfer_error<R>("foreign::with: result"));
    if (home_ == shard_id()) co_return fn(*p_, std::move(args)...);
    co_return co_await on_shard(
        home_, [](std::uintptr_t obj, A... a) { return F{}(*reinterpret_cast<element_type*>(obj), std::move(a)...); },
        reinterpret_cast<std::uintptr_t>(p_.get()), std::move(args)...);
  }

  foreign copy() const
    requires detail::is_shared_pointer<P>
  {
    return foreign(p_, home_);
  }

 private:
  foreign(P p, std::size_t home) noexcept : p_(std::move(p)), home_(home) {}

  static void send_home(P p, std::size_t home) noexcept {
    if (!p) return;
    auto* s = shards::current();
    if (!s || home == shard_id() || home >= s->size()) return;  // at home, or no runtime: destroyed here
    try {
      s->send(home, [p = std::move(p)]() mutable { p.reset(); });  // destroyed at home, in message order
    } catch (...) {  // the message could not be made: destroyed here rather than leaked
    }
  }

  P p_;
  std::size_t home_;
};

}  // namespace cbot
