import std;
import cbot.core;
import cbot.bot.router;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using cbot::task;

struct ban_args {
  [[=cbot::help("who to ban: an id or @username")]] std::string who;
  [[=cbot::help("for how many hours"), =cbot::range(1, 720)]] std::optional<int> hours;
  [[=cbot::help("why")]] std::optional<std::string> reason;  // the last string takes the rest of the line
};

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
    expect(seconds == 0 && t.size() == 1 && t[0].contains("Usage: /remind <s> <text>"),
           std::format("usage for '{}': {}", bad, t.empty() ? "" : t[0]));
  }
  bot.text("/page");
  expect(page == std::nullopt, "optional absent -> nullopt");
  bot.text("/page 3");
  expect(page == 3, "optional present");
  auto t = texts(bot.text("/page 3 4"));
  expect(page == 3 && t.size() == 1 && t[0].contains("Usage: /page [p]"), "extra words -> usage with [optional]");
  t = texts(bot.text("/named x"));
  expect(t.size() == 1 && t[0].contains("Usage: /named <count> <what>"), "usage names the parameters");

  // ---- spec I.1: arguments as a struct, automatic /help ----
  ban_args got{};
  int bans = 0;
  r.command("ban", "Ban a user", [&](context&, ban_args a) {
    got = a;
    ++bans;
  });
  r.add_help("help");
  bot.text("/ban @bob 24 spam and more");
  expect(bans == 1 && got.who == "@bob" && got.hours == 24 && got.reason == "spam and more", "struct arguments by field");
  bot.text("/ban @bob");
  expect(bans == 2 && got.who == "@bob" && !got.hours && !got.reason, "optional fields stay empty");
  for (auto bad : {"/ban", "/ban @bob 999", "/ban @bob x"}) {
    t = texts(bot.text(bad));
    expect(bans == 2 && t.size() == 1 && t[0].contains("/ban <who> [hours] [reason]") && t[0].contains("who to ban"),
           std::format("struct usage with field help for '{}': {}", bad, t.empty() ? "" : t[0]));
  }
  t = texts(bot.text("/help"));
  expect(t.size() == 1 && t[0].contains("/ban") && t[0].contains("Ban a user") && !t[0].contains("/pong"),
         "/help lists the commands with a description");
  t = texts(bot.text("/help ban"));
  expect(t.size() == 1 && t[0].contains("/ban <who> [hours] [reason]") && t[0].contains("for how many hours"), "/help <command>");
  t = texts(bot.text("/help nothing"));
  expect(t.size() == 1 && t[0].contains("/nothing"), "/help of an unknown command says so");

  bot.language("ru");
  t = texts(bot.text("/remind"));
  expect(t.size() == 1 && t[0].contains("Формат: /remind"), "usage in the user's language");
  return finish();
}
