import std;
import cbot.prelude;
import cbot.bot.queue;
import cbot.testing;

using namespace cbot::prelude;
using namespace std::chrono_literals;
using cbot::bot::update_queue;

int main() {
  cbot::net::event_loop loop;
  update_queue q;
  std::vector<std::string> trace;

  auto job = [&](std::string name, std::chrono::milliseconds d) {
    return [&trace, name, d]() -> task<> {
      trace.push_back(name + ">");
      co_await sleep(d);
      trace.push_back("<" + name);
    };
  };

  // same chat: strictly one after another, in arrival order
  q.push(5, job("a", 30ms));
  q.push(5, job("b", 1ms));
  q.push(5, job("c", 1ms));
  expect(q.in_flight() == 3, "in_flight counts queued jobs");
  expect(loop.run(q.idle(2s)), "idle() after all jobs");
  expect(trace == std::vector<std::string>{"a>", "<a", "b>", "<b", "c>", "<c"}, "same key runs sequentially");

  // different chats (and keyless updates) overlap
  trace.clear();
  q.push(1, job("x", 30ms));
  q.push(2, job("y", 30ms));
  q.push(std::nullopt, job("z", 30ms));
  expect(loop.run(q.idle(2s)), "idle() after parallel jobs");
  expect(trace.size() == 6 && trace[0] == "x>" && trace[1] == "y>" && trace[2] == "z>", "different keys run in parallel");

  // a throwing job does not block its chat
  trace.clear();
  q.push(7, []() -> task<> {
    throw std::runtime_error("boom");
    co_return;
  });
  q.push(7, job("after", 1ms));
  expect(loop.run(q.idle(2s)) && trace.size() == 2, "chat continues after a failing job");

  // idle() gives up after the timeout
  q.push(9, job("slow", 300ms));
  expect(!loop.run(q.idle(20ms)), "idle() times out");
  expect(loop.run(q.idle(2s)), "then completes");

  // key_of picks the chat, else the user
  tg::update u;
  u.message = tg::message{};
  u.message->chat.id = 42;
  expect(update_queue::key_of(u) == 42, "key_of message chat");
  tg::update cb;
  cb.callback_query = tg::callback_query{};
  cb.callback_query->from.id = 77;
  expect(update_queue::key_of(cb) == 77, "key_of inline callback falls back to user");
  expect(!update_queue::key_of(tg::update{}), "key_of empty update");
  return finish();
}
