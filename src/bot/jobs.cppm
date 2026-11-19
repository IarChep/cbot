// Scheduled work on the event loop.
export module cbot.bot.jobs;
import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.storage.database;

export namespace cbot {

// Next `time_of_day` (UTC) strictly after `now`.
std::chrono::sys_seconds next_daily(std::chrono::sys_seconds now, std::chrono::seconds time_of_day);

// Scheduled work on the event loop (reminders, mailings, cleanups). A job that throws is logged;
// repeating jobs keep their schedule.
//
// Closures (run_once, run_repeating, run_daily) live in memory. Persistent one-shot jobs survive a
// restart: the job is a struct, stored in KV as "job:<id>", and handled by the function registered
// for its type:
//   b.jobs.on<reminder>([](bot& b, reminder r) -> task<> { ... });
//   auto id = co_await c.bot().jobs.after(10s, reminder{c.chat_id(), "tea"});
// At least once: the record is removed after the handler ran (a crash in between repeats it); a
// handler that throws is logged and its record removed (no retries).
class jobs_t {
 public:
  using job = std::move_only_function<task<void>()>;
  using id = std::uint64_t;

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
  task<std::string> after(std::chrono::seconds delay, const T& payload) {
    return at(std::chrono::system_clock::now() + delay, payload);
  }
  template <json::serializable T>
  task<std::string> at(std::chrono::system_clock::time_point when, const T& payload) {
    if (!db_) throw cbot::error("jobs are available after the bot has started");
    return schedule(std::string(json::qualified_name<T>()), json::serialize(payload),
                    std::chrono::duration_cast<std::chrono::seconds>(when.time_since_epoch()).count());
  }
  // false if there was no such job (already run or cancelled)
  task<bool> cancel(std::string job_id);

  // Loads stored jobs and schedules them (overdue ones run now); bot::run calls it.
  template <class Owner>
  task<void> start(Owner& owner, storage::database& db) {
    owner_ = &owner;
    return load(db);
  }
  // Another shard's scheduler (spec B.8): the persistent-job handlers and the owner, no jobs.
  // Its closures run on the shard that creates them; attach() it to that shard's storage.
  jobs_t fork() const {
    jobs_t j;
    j.typed_ = typed_;
    j.owner_ = owner_;
    return j;
  }
  // Binds storage without loading stored jobs (they are loaded once, by start() on shard 0).
  void attach(storage::database& db) { db_ = &db; }

 private:
  // copyable: every shard gets a copy (fork)
  using typed_handler = std::copyable_function<task<void>(std::any& owner, std::string payload)>;
  task<std::string> schedule(std::string type, std::string payload, std::int64_t run_at);
  task<void> load(storage::database& db);
  void arm(std::string job_id, std::int64_t run_at);
  task<void> fire(std::string job_id, std::int64_t run_at);

  std::unordered_map<std::string, typed_handler> typed_;  // qualified type name -> handler
  std::any owner_;
  storage::database* db_ = nullptr;

  id add(std::shared_ptr<state> s);
  std::unordered_map<id, std::shared_ptr<state>> jobs_;
  id next_id_ = 1;
};

// The first parameter of a handler lambda: the owner type.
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
  return *this;
}

}  // namespace cbot
