// Persistent jobs and daily ticks.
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
// Ticks 1, 2, 3, ... at `utc_time_of_day` (seconds after midnight UTC) every day — as every(), for a
// service's run(): while (co_await ticks.next()) ...
async_generator<std::size_t> daily(std::chrono::seconds utc_time_of_day);

// Persistent one-shot jobs (reminders, mailings): the job is a struct, stored in the collection
// "jobs" under its id, and handled by the module method marked [[=cbot::on::job]] for its type:
//   [[=cbot::on::job]] task<> remind(cbot::job_context& c, reminder r);
//   auto id = co_await c.jobs().after(10s, reminder{c.chat_id(), "tea"});
// It survives a restart. At least once: the record is removed after the handler ran (a crash in
// between repeats it); a handler that throws is logged and its record removed (no retries).
// Repeating work belongs to a service's run() (every(), daily()).
//
// Every shard has its own scheduler: a job runs on shard_of(its [[=cbot::shard_key]] field), else on
// the shard that schedules it (shard 0 for jobs loaded at start). Calling a scheduler of another
// shard of the same runtime uses the calling shard's.
class jobs_t {
 public:
  jobs_t() = default;
  jobs_t(const jobs_t&) = delete;
  jobs_t& operator=(const jobs_t&) = delete;
  ~jobs_t();

  template <json::serializable T>
  inline task<std::string> after(std::chrono::seconds delay, const T& payload) {
    return at(std::chrono::system_clock::now() + delay, payload);
  }
  // The handler of job type T (a module's on::job, registered on every shard's own scheduler);
  // registering a type again replaces its handler.
  template <json::serializable T, class Fn>
  jobs_t& on_job(Fn handler);
  template <json::serializable T>
  inline task<std::string> at(std::chrono::system_clock::time_point when, const T& payload) {
    if (!store_) throw cbot::error("jobs are available after the bot has started");
    if (!handles(std::string(json::qualified_name<T>())))  // refused now, not lost when it is due
      throw cbot::error(std::format("jobs: no handler for job type {} (mark a module method [[=cbot::on::job]])",
                                    json::qualified_name<T>()));
    return schedule(std::string(json::qualified_name<T>()), json::serialize(payload),
                    std::chrono::duration_cast<std::chrono::seconds>(when.time_since_epoch()).count());
  }
  // false if there was no such job (already run or cancelled)
  task<bool> cancel(std::string job_id);

  void attach(job_store& store);  // this shard's job collection; this becomes the shard's scheduler
  task<void> resume_stored();     // loads stored jobs and arms them (overdue ones run now), once every shard is up
  // Cancels every pending job of this scheduler and waits until the running ones have ended.
  task<void> close();
  // The calling shard's scheduler (the last one attached on this thread), or nullptr.
  static jobs_t* current() noexcept;

 private:
  using typed_handler = std::move_only_function<task<void>(std::string payload)>;
  using key_fn = std::optional<std::int64_t> (*)(const std::string& payload);
  task<std::string> schedule(std::string type, std::string payload, std::int64_t run_at);
  void arm(std::string job_id, std::int64_t run_at);
  // arm() on the shard of the payload's shard_key (else on `fallback`)
  void arm_for(const std::string& type, const std::string& payload, std::string job_id, std::int64_t run_at,
               std::size_t fallback);
  // The calling shard's scheduler when this one belongs to another shard of the same runtime.
  jobs_t* elsewhere() const noexcept;
  task<void> fire(std::string job_id, std::int64_t run_at);
  inline bool handles(const std::string& type) const { return handlers_.contains(type); }

  std::unordered_map<std::string, typed_handler> handlers_;  // qualified type name -> handler
  std::unordered_map<std::string, key_fn> keys_;             // qualified type name -> its shard key
  job_store* store_ = nullptr;
  shards* runtime_ = nullptr;  // set by attach() under shards
  std::size_t home_ = 0;       // the shard attach() ran on
  scope tasks_{scope::errors::log};
};

// The member of T annotated [[=cbot::shard_key]], or a null reflection.
template <class T>
consteval std::meta::info shard_key_of() {
  for (auto m : std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))
    if (!std::meta::annotations_of_with_type(m, ^^cbot::shard_key).empty()) return m;
  return std::meta::info{};
}

template <json::serializable T, class Fn>
jobs_t& jobs_t::on_job(Fn handler) {
  auto key = std::string(json::qualified_name<T>());
  handlers_.insert_or_assign(key, [f = std::move(handler)](std::string payload) mutable {
    auto v = json::parse<T>(payload);
    if (!v) throw storage_error(std::format("job {}: {}", json::qualified_name<T>(), v.error()));
    return f(std::move(*v));
  });
  keys_.insert_or_assign(key, [](const std::string& payload) -> std::optional<std::int64_t> {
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
