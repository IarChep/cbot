// The jobs example without Telegram, on virtual time (one thread).
import std;
import cbot;
import cbot.testing;
import cbot.testing.harness;
import examples.jobs;

int main() {
  cbot::testing::harness<^^examples::jobs> t({.threads = 1, .virtual_time = true});
  t.user(5).send("/remind 2 tea");
  expect(t.replied("OK, in 2 min."), "a job is scheduled");
  t.advance(std::chrono::minutes(1));
  expect(std::ranges::none_of(t.bot().settle(), [](auto& s) { return s.json.contains("Reminder"); }), "not yet");
  t.advance(std::chrono::minutes(2));
  expect(std::ranges::any_of(t.bot().settle(), [](auto& s) { return s.json.contains("Reminder: tea"); }),
         "the job runs its handler");
  for (auto bad : {"/remind 0 tea", "/remind -3 tea", "/remind 2000 tea", "/remind 5"}) {
    t.user(5).send(bad);
    expect(t.replied("Usage: /remind") && !t.replied("OK, in"), std::format("{}: usage, no job", bad));
  }
  return finish();
}
