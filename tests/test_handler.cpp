import std;
import cbot.net;
import cbot.bot.router;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using net::task;

std::vector<std::string> texts(const std::vector<testing::sent>& out) {
  std::vector<std::string> t;
  for (auto& s : out)
    if (s.method == "sendMessage") t.push_back(s.json);
  return t;
}

int main() {
  testing::fake_bot bot;
  auto& r = bot.routes();
  bool called = false;
  int seconds = 0;
  std::string rest;
  std::optional<int> page = -1;

  r.command("pong", [](context&) { return "pong"; });
  r.command("void", [&](context&) { called = true; });
  r.command("empty", [](context&) { return std::string(); });
  r.command("async", [](context&) -> task<std::string> { co_return "later"; });
  r.command("remind", [&](context&, int s, std::string text) -> task<> {
    seconds = s;
    rest = text;
    co_return;
  });
  r.command("page", [&](context&, std::optional<int> p) { page = p; });
  r.command("named", [](context&, int count, std::string what) { return std::format("{} {}", count, what); });
  // r.command("bad", [](context&, bool) {});  // must not compile: unsupported argument (checked manually)
  // r.on_text([](int) {});                      // must not compile: static_assert names the signatures (checked manually)

  auto out = bot.text("/pong");
  expect(out.size() == 1 && out[0].json.contains(R"("text":"pong")"), "returned text is sent");
  bot.text("/void");
  expect(called, "void handler called");
  expect(bot.text("/empty").empty(), "empty text: nothing sent");
  expect(texts(bot.text("/async")).at(0).contains("later"), "task<std::string> result is sent");

  bot.text("/remind 10 buy milk");
  expect(seconds == 10 && rest == "buy milk", "int + rest-of-line string");
  seconds = 0;
  for (auto bad : {"/remind x y", "/remind", "/remind 10", "/remind 99999999999 x"}) {
    auto t = texts(bot.text(bad));
    expect(seconds == 0 && t.size() == 1 && (t[0].contains("Usage: /remind <s> <text>") || t[0].contains("Usage: /remind <arg1> <arg2>")),
           std::format("usage for '{}': {}", bad, t.empty() ? "" : t[0]));
  }
  bot.text("/page");
  expect(page == std::nullopt, "optional absent -> nullopt");
  bot.text("/page 3");
  expect(page == 3, "optional present");
  auto t = texts(bot.text("/page 3 4"));
  expect(page == 3 && t.size() == 1 && (t[0].contains("[p]") || t[0].contains("[arg1]")), "extra words -> usage with [optional]");
  t = texts(bot.text("/named x"));
  expect(t.size() == 1 && t[0].contains("Usage: /named <count> <what>"), "usage names the parameters");
  t = texts(bot.text("/remind"));
  std::println("coroutine lambda usage: {}", t.empty() ? "" : t[0]);

  bot.language("ru");
  t = texts(bot.text("/remind"));
  expect(t.size() == 1 && t[0].contains("Формат: /remind"), "usage in the user's language");
  return finish();
}
