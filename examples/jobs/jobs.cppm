// Jobs: work scheduled for later. A job is stored until it runs, so it outlives a restart of the bot;
// the type of its payload picks the handler marked [[=cbot::on::job]].
export module examples.jobs;
import std;
import cbot;

export namespace examples::jobs {

struct reminder {
  [[=cbot::shard_key{}]] std::int64_t chat = 0;  // the job runs on this chat's shard
  std::string text;
};

struct [[=cbot::module("jobs")]] jobs {
  [[=cbot::on::command("remind", "Remind me: /remind 10 tea")]]
  cbot::task<std::string> remind(cbot::context& c, int minutes, std::optional<std::string> text);
  // A job has no update, so its handler gets a job_context: the Bot API, storage, the scheduler.
  [[=cbot::on::job]] cbot::task<> fire(cbot::job_context& j, reminder r);
};

}  // namespace examples::jobs
