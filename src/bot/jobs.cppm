// Scheduled work on the event loop.
export module cbot.bot.jobs;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;

export namespace cbot {

// Next `time_of_day` (UTC) strictly after `now`.
std::chrono::sys_seconds next_daily(std::chrono::sys_seconds now, std::chrono::seconds time_of_day);

// Scheduled work on the event loop (reminders, mailings, cleanups). A job that throws is logged;
// repeating jobs keep their schedule.
class jobs_t {
 public:
  using job = std::move_only_function<net::task<void>()>;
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

 private:
  id add(std::shared_ptr<state> s);
  std::unordered_map<id, std::shared_ptr<state>> jobs_;
  id next_id_ = 1;
};

}  // namespace cbot
