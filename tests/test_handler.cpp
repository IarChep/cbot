import std;
import cbot.core;
import cbot.tg.api;
import cbot.bot.router;
import cbot.modules;
import cbot.testing.bot;
import cbot.testing.harness;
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

// Handler forms and command arguments, as module methods (rules: test_modules and compile-time checks).
namespace hm {
bool g_called = false;
int g_seconds = 0;
std::string g_rest;
std::optional<int> g_page = -1;
ban_args g_got{};
int g_bans = 0;
struct [[=cbot::module("forms")]] forms {
  [[=cbot::on::command("pong")]] std::string pong(context&) { return "pong"; }
  [[=cbot::on::command("void")]] void nothing(context&) { g_called = true; }
  [[=cbot::on::command("empty")]] std::string empty(context&) { return std::string(); }
  [[=cbot::on::command("async")]] task<std::string> later(context&);
  [[=cbot::on::command("remind")]] void remind(context&, int s, std::string text) {
    g_seconds = s;
    g_rest = text;
  }
  [[=cbot::on::command("page")]] void page(context&, std::optional<int> p) { g_page = p; }
  [[=cbot::on::command("named")]] std::string named(context&, int count, std::string what) { return std::format("{} {}", count, what); }
  [[=cbot::on::command("ban", "Ban a user")]] void ban(context&, ban_args a) {
    g_got = a;
    ++g_bans;
  }
};
task<std::string> forms::later(context&) { co_return "later"; }
}  // namespace hm

namespace hd {  // documents from the test bench (litbot plan task 1)
struct [[=cbot::module("docs")]] docs {
  [[=cbot::on::media(cbot::media_kind::document)]] std::string got(context& c) {
    auto& d = *c.msg().document;
    return "doc " + d.file_name.value_or("") + " " + d.file_id;
  }
  [[=cbot::on::command("upload")]] task<> upload(context& c);
};
task<> docs::upload(context& c) {
  auto m = co_await c.ask<tg::message>("send a file");
  co_await c.reply(m.document ? "asked " + m.document->file_id : std::string("no file"));
}
}  // namespace hd

int main() {
  for (std::size_t n : {std::size_t(1), std::size_t(4)}) {
    testing::harness<^^hd> t({.threads = n});
    t.user(5).send_document("F1", "r.docx");
    expect(t.replied("doc r.docx F1"), std::format("N={}: a document reaches on::media(document)", n));
    t.user(5).send("/upload");
    t.user(5).send_document("F2", "x.docx");
    expect(t.replied("asked F2"), std::format("N={}: ask<tg::message> gets a document", n));
  }
  testing::harness<^^hm> t0({.threads = 1});
  auto& bot = t0.bot();
  bool& called = hm::g_called;
  int& seconds = hm::g_seconds;
  std::string& rest = hm::g_rest;
  std::optional<int>& page = hm::g_page;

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
  ban_args& got = hm::g_got;
  int& bans = hm::g_bans;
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

  // the library's own texts are plain: escaped for the bot's parse_mode (a live /review with HTML failed)
  bot.configure([](services& s) { s.api.default_parse_mode = "HTML"; });
  t = texts(bot.text("/remind"));
  expect(t.size() == 1 && t[0].contains("/remind &lt;s&gt; &lt;text&gt;") && !t[0].contains("<s>"), "usage escaped for HTML");
  t = texts(bot.text("/help ban"));
  expect(t.size() == 1 && t[0].contains("&lt;who&gt;"), "/help <command> escaped for HTML");
  bot.configure([](services& s) { s.api.default_parse_mode = "MarkdownV2"; });
  t = texts(bot.text("/page 3 4"));
  expect(t.size() == 1 && t[0].contains(R"(\\[p\\])"), std::format("usage escaped for MarkdownV2: {}", t.empty() ? "" : t[0]));
  bot.configure([](services& s) { s.api.default_parse_mode = ""; });
  bot.language("ru");
  t = texts(bot.text("/remind"));
  expect(t.size() == 1 && t[0].contains("Формат: /remind"), "usage in the user's language");
  return finish();
}
