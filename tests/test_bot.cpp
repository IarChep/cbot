import std;
import cbot.core;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

int main() {
  testing::fake_bot bot;
  bot.routes().command("ping", [](context&) { return "pong"; });
  auto out = bot.text("/ping");
  expect(out.size() == 1 && out[0].method == "sendMessage" && out[0].json.contains(R"("text":"pong")"), "ping -> pong");

  std::vector<std::string> order;
  bot.routes().on_text([&](context& c) -> task<> {
    if (c.text() == "first") co_await cbot::sleep(20ms);
    order.push_back(std::string(c.text()));
  });
  bot.push_text("first");
  bot.push_text("second");
  bot.push_text("other chat", 2, 2);
  bot.settle();
  expect(order.size() == 3 && order[0] == "other chat" && order[1] == "first" && order[2] == "second",
         "one chat in order, other chats in parallel");

  out = bot.press("x");
  expect(out.size() == 1 && out[0].method == "answerCallbackQuery", "unhandled button is still answered");
  expect(bot.loop().run(bot.dispatch().idle(1s)) && bot.dispatch().in_flight() == 0, "idle after completion");
  return finish();
}
