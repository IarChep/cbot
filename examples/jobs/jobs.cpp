module examples.jobs;
import std;
import cbot;

namespace examples::jobs {

cbot::task<std::string> jobs::remind(cbot::context& c, int minutes, std::optional<std::string> text) {
  if (minutes < 1 || minutes > 1440 || !text) co_return "Usage: /remind <minutes 1-1440> <text>";
  // Stored now, armed as a timer; a job of a type no on::job handler takes is refused right here.
  // Repeating work is not a job: it belongs to a service's run() (the services example).
  (void)co_await c.jobs().after(std::chrono::minutes(minutes), reminder{c.chat_id(), *text});
  co_return std::format("OK, in {} min.", minutes);
}

cbot::task<> jobs::fire(cbot::job_context& j, reminder r) {
  (void)co_await j.api().send_message({.chat_id = r.chat, .text = std::format("Reminder: {}", r.text)});
}

}  // namespace examples::jobs
