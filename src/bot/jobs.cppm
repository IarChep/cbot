// Scheduled work on the event loop.
export module cbot.bot.jobs;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage.collection;

export namespace cbot {

// A persistent job as it is stored (collection "jobs": job id -> job_record).
struct job_record {
  std::string type;  // qualified name of the payload struct
  json::raw_json payload;
  std::int64_t run_at = 0;  // unix seconds
};
using job_store = storage::collection<std::string, job_record>;

// Next `time_of_day` (UTC) strictly after `now`.
std::chrono::sys_seconds next_daily(std::chrono::sys_seconds now, std::chrono::seconds time_of_day);

// Scheduled work on the event loop (reminders, mailings, cleanups). A job that throws is logged;
// repeating jobs keep their schedule.
//
// Closures (run_once, run_repeating, run_daily) live in memory. Persistent one-shot jobs survive a
// restart: the job is a struct, stored in the collection "jobs" under its id, and handled by the function registered
// for its type:
//   b.jobs.on<reminder>([](bot& b, reminder r) -> task<> { ... });
//   auto id = co_await c.bot().jobs.after(10s, reminder{c.chat_id(), "tea"});
// At least once: the record is removed after the handler ran (a crash in between repeats it); a
// handler that throws is logged and its record removed (no retries).
//
// Under shards every shard has its own scheduler (a fork of the bot's): closures run on the shard
// that creates them, and a persistent job runs on shard_of(its [[=cbot::shard_key]] field), else on
// the shard that schedules it (shard 0 for jobs loaded at start). Calling a scheduler of another
// shard of the same runtime (c.bot().jobs from any handler) uses the calling shard's.
class jobs_t {
 public:
  using job = std::move_only_function<task<void>()>;
  using id = std::uint64_t;

  jobs_t() = default;
  // Another shard's scheduler: the persistent-job handlers and the owner, no jobs:
  //   jobs_t mine(bot.jobs, jobs_t::fork_of);
  static constexpr struct fork_t {
  } fork_of{};
  inline jobs_t(const jobs_t& proto, fork_t) : typed_(proto.typed_), keys_(proto.keys_), owner_(proto.owner_) {}
  jobs_t(const jobs_t&) = delete;
  jobs_t& operator=(const jobs_t&) = delete;
  ~jobs_t();

  id run_once(std::chrono::milliseconds delay, job j);
  id run_repeating(std::chrono::milliseconds interval, job j, std::optional<std::chrono::milliseconds> first = {});
  // shortcut: UTC only; add a time zone parameter if local times are needed
  id run_daily(std::chrono::seconds utc_time_of_day, job j);
  bool cancel(id job_id);  // false if unknown or already finished

  struct state {
    job fn;
    bool cancelled = false;
    bool done = false;
  };

  // The handler for persistent jobs of type T: (Owner&, T) -> task<>, Owner = what start() gets
  // (cbot::bot for a running bot). One handler per type.
  template <json::serializable T, class Fn>
  jobs_t& on(Fn handler);
  template <json::serializable T>
  inline task<std::string> after(std::chrono::seconds delay, const T& payload) {
    return at(std::chrono::system_clock::now() + delay, payload);
  }
  template <json::serializable T>
  inline task<std::string> at(std::chrono::system_clock::time_point when, const T& payload) {
    if (!store_) throw cbot::error("jobs are available after the bot has started");
    return schedule(std::string(json::qualified_name<T>()), json::serialize(payload),
                    std::chrono::duration_cast<std::chrono::seconds>(when.time_since_epoch()).count());
  }
  // false if there was no such job (already run or cancelled)
  task<bool> cancel(std::string job_id);

  // Loads stored jobs and schedules them (overdue ones run now); bot::run calls it.
  template <class Owner>
  inline task<void> start(Owner& owner, job_store& store) {
    set_owner(owner);
    attach(store);
    return resume_stored();
  }
  // start() in steps, for shards: owner and storage first, stored jobs once every shard is up.
  template <class Owner>
  inline void set_owner(Owner& owner) {
    owner_ = &owner;
  }
  void attach(job_store& store);  // this shard's job collection; this becomes the shard's scheduler
  task<void> resume_stored();          // loads stored jobs and arms them (overdue ones run now)
  // Cancels every running and pending job of this scheduler and waits until they have ended.
  task<void> close();
  // The calling shard's scheduler (the last one attached on this thread), or nullptr.
  static jobs_t* current() noexcept;

 private:
  // copyable: every shard gets a copy (fork)
  using typed_handler = std::copyable_function<task<void>(std::any& owner, std::string payload)>;
  task<std::string> schedule(std::string type, std::string payload, std::int64_t run_at);
  void arm(std::string job_id, std::int64_t run_at);
  // arm() on the shard of the payload's shard_key (else on `fallback`)
  void arm_for(const std::string& type, const std::string& payload, std::string job_id, std::int64_t run_at,
               std::size_t fallback);
  // The calling shard's scheduler when this one belongs to another shard of the same runtime.
  jobs_t* elsewhere() const noexcept;
  task<void> fire(std::string job_id, std::int64_t run_at);

  using key_fn = std::optional<std::int64_t> (*)(const std::string& payload);
  std::unordered_map<std::string, typed_handler> typed_;  // qualified type name -> handler
  std::unordered_map<std::string, key_fn> keys_;          // qualified type name -> its shard key
  std::any owner_;
  job_store* store_ = nullptr;
  shards* runtime_ = nullptr;  // set by attach() under shards
  std::size_t home_ = 0;       // the shard attach() ran on
  scope tasks_{scope::errors::log};

  id add(std::shared_ptr<state> s);
  std::unordered_map<id, std::shared_ptr<state>> jobs_;
  id next_id_ = 1;
};

// The first parameter of a handler lambda: the owner type.
// The member of T annotated [[=cbot::shard_key]], or a null reflection.
template <class T>
consteval std::meta::info shard_key_of() {
  for (auto m : std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))
    if (!std::meta::annotations_of_with_type(m, ^^cbot::shard_key).empty()) return m;
  return std::meta::info{};
}

template <class M> struct job_owner;
template <class C, class R, class O, class... A> struct job_owner<R (C::*)(O, A...)> { using type = O; };
template <class C, class R, class O, class... A> struct job_owner<R (C::*)(O, A...) const> { using type = O; };

template <json::serializable T, class Fn>
jobs_t& jobs_t::on(Fn handler) {
  auto key = std::string(json::qualified_name<T>());
  if (typed_.contains(key)) throw std::logic_error(std::format("jobs.on<{}>: a handler is already registered", key));
  typed_.emplace(key, [f = std::move(handler)](std::any& owner, std::string payload) mutable -> task<void> {
    auto v = json::parse<T>(payload);
    if (!v) throw storage_error(std::format("job {}: {}", json::qualified_name<T>(), v.error()));
    using F = std::remove_cvref_t<decltype(f)>;
    using O = std::remove_cvref_t<typename job_owner<decltype(&F::operator())>::type>;
    auto* o = std::any_cast<O*>(&owner);
    if (!o) throw std::logic_error("jobs.on<T>: the handler's first parameter must be the type given to start()");
    co_await f(**o, std::move(*v));
  });
  keys_.emplace(key, [](const std::string& payload) -> std::optional<std::int64_t> {
    constexpr auto m = shard_key_of<T>();
    if constexpr (m == std::meta::info{}) {
      return std::nullopt;
    } else {
      auto v = json::parse<T>(payload);
      if (!v) return std::nullopt;
      return std::int64_t((*v).[:m:]);
    }
  });
  return *this;
}

}  // namespace cbot
