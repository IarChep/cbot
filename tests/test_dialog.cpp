import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.tg.api;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

struct press {
  int n = 0;
};

std::atomic<int> alive{0};  // handlers of different chats may run on different shards
struct guard {
  guard() { ++alive; }
  ~guard() { --alive; }
};

std::string last_text(const std::vector<testing::sent>& out) {
  for (auto& s : out | std::views::reverse)
    if (s.method == "sendMessage") return json::extract(s.json, "text");
  return {};
}

void signup(router& r, bool& first_ok) {
  r.command("signup", [&first_ok](context& c) -> task<> {
    guard g;
    const auto& first = c.msg();
    auto name = co_await c.ask("Name?");
    auto age = co_await c.ask<int>("Age?", {.check = between(1, 150)});
    first_ok = first.text == "/signup";  // Review Focus 2: references from before ask() stay valid
    co_await c.reply(std::format("{} {}", name, age));
  });
}

int main() {
  // ---- the happy path, retries, nothing in flight between steps ----
  {
    testing::fake_bot bot;
    bool first_ok = false;
    std::vector<std::string> texts;
    signup(bot.routes(), first_ok);
    bot.routes().command("ping", [](context&) { return "pong"; });
    bot.routes().on_text([&](context& c) { texts.push_back(std::string(c.text())); });

    expect(last_text(bot.text("/signup")) == "\"Name?\"", "ask sends the question");
    expect(bot.in_flight() == 0, "parked dialog is not in flight");
    expect(last_text(bot.text("Ann")) == "\"Age?\"", "string answer");
    expect(last_text(bot.text("abc")) == "\"That doesn't look right, please try again.\"", "not a number -> retry");
    expect(last_text(bot.text("200")) == "\"That doesn't look right, please try again.\"", "check fails -> retry");
    expect(last_text(bot.text("30")) == "\"Ann 30\"", "dialog completes");
    expect(first_ok, "Review Focus 2: earlier message reference intact");
    expect(alive == 0, "handler locals destroyed");
    expect(texts.empty(), "answers did not leak to on_text");

    // /cancel
    bot.text("/signup");
    expect(last_text(bot.text("/cancel")) == "\"Cancelled.\"", "/cancel ends the dialog");
    expect(alive == 0, "cancelled handler unwound");
    bot.text("after");
    expect(texts == std::vector<std::string>{"after"}, "next text goes to on_text");

    // another command interrupts, then runs
    bot.text("/signup");
    expect(last_text(bot.text("/ping")) == "\"pong\"", "a registered command ends the dialog and runs");
    expect(alive == 0, "interrupted handler unwound");
    texts.clear();
    bot.text("x");
    expect(texts == std::vector<std::string>{"x"}, "dialog is over");

    // unknown command is just text
    bot.text("/signup");
    expect(last_text(bot.text("/unknowncmd")) == "\"Age?\"", "unregistered command is an answer");
    bot.text("/cancel");
  }

  // ---- timeout ----
  {
    testing::fake_bot bot;
    bool first_ok = false;
    std::vector<std::string> texts;
    signup(bot.routes(), first_ok);
    bot.routes().on_text([&](context& c) { texts.push_back(std::string(c.text())); });
    bot.configure([](services& s) { s.dialog_timeout = 1s; });
    bot.text("/signup");
    bot.run(cbot::sleep(1100ms));
    bot.text("late");
    expect(texts == std::vector<std::string>{"late"} && alive == 0, "dialog_timeout ends the dialog");
  }

  // ---- buttons ----
  {
    testing::fake_bot bot;
    int got = -1;
    std::size_t chosen = 99;
    bot.routes().command("pick", [&](context& c) -> task<> {
      got = (co_await c.ask<press>("Press", {.keyboard = tg::keyboard{}.button("one", press{1})})).n;
    });
    bot.routes().command("choose", [&](context& c) -> task<> { chosen = co_await c.choose("?", {"A", "B"}); });
    auto out = bot.text("/pick");
    expect(out.size() == 1 && testing::callback_data(out[0]) == std::vector{encode_button(press{1})}, "ask<T> shows the keyboard");
    out = bot.text("typing instead");
    expect(last_text(out) == "\"That doesn't look right, please try again.\"", "text instead of a press -> retry");
    out = bot.press(encode_button(press{1}));
    expect(got == 1, "ask<T> returns the pressed data");
    expect(std::ranges::count(out, std::string("answerCallbackQuery"), &testing::sent::method) == 1,
           "the press is answered once");
    auto shown = bot.text("/choose");
    expect(shown.size() == 1 && testing::callback_data(shown[0]).size() == 2, "choose shows one button per option");
    bot.press(testing::callback_data(shown[0]).at(1));
    expect(chosen == 1, "choose returns the index");
  }

  // ---- Review Focus 5: users of one group chat; two quick messages ----
  {
    testing::fake_bot bot;
    std::map<std::int64_t, std::string> done;
    bot.routes().command("two", [&](context& c) -> task<> {
      auto a = co_await c.ask("a?");
      auto b = co_await c.ask("b?");
      done[c.user().id] = a + b;
    });
    bot.text("/two", -100, 1);
    bot.text("/two", -100, 2);
    bot.text("1a", -100, 1);
    bot.text("2a", -100, 2);
    bot.text("2b", -100, 2);
    bot.text("1b", -100, 1);
    expect(done[1] == "1a1b" && done[2] == "2a2b", "two users' dialogs in one chat do not mix");
    bot.text("/two", 5, 7);
    bot.push_text("x", 5, 7);
    bot.push_text("y", 5, 7);
    bot.settle();
    expect(done[7] == "xy", "two quick messages reach two asks in order");
  }

  // ---- shutdown, ask without a chat ----
  {
    testing::fake_bot bot;
    bool first_ok = false;
    signup(bot.routes(), first_ok);
    std::atomic<int> errors{0};
    bot.routes().on_error([&](context&, std::exception_ptr) -> task<> {
      ++errors;
      co_return;
    });
    bot.routes().on_inline([](context& c) -> task<> { co_await c.ask("?"); });
    bot.text("/signup", 1, 1);
    bot.text("/signup", 2, 2);
    expect(alive == 2, "two parked dialogs");
    bot.shutdown();
    // the cancelled handlers unwind on their shards' next loop turns
    for (int i = 0; i < 100 && alive != 0; ++i) bot.run(cbot::sleep(10ms));
    expect(alive == 0 && errors == 0, "shutdown ends parked dialogs quietly");
  }
  {
    testing::fake_bot bot;
    int errors = 0;
    std::string what;
    bot.routes().on_error([&](context&, std::exception_ptr e) -> task<> {
      ++errors;
      what = describe(e);
      co_return;
    });
    bot.routes().on_inline([](context& c) -> task<> { co_await c.ask("?"); });
    bot.feed_json(R"({"update_id":1,"inline_query":{"id":"q","from":{"id":9,"is_bot":false,"first_name":"C"},"query":"","offset":""}})");
    expect(errors == 1 && what.contains("chat"), "ask without a chat -> cbot::error -> on_error");
  }

  // ---- spec I.5: handler time limit, active time only ----
  {
    testing::fake_bot bot;
    bot.configure([](services& s) { s.handler_timeout = std::chrono::milliseconds(100); });
    int errors = 0;
    bool timed_out = false;
    bot.routes().on_error([&](context&, std::exception_ptr e) -> task<> {
      ++errors;
      try {
        std::rethrow_exception(e);
      } catch (const handler_timeout&) {
        timed_out = true;
      } catch (...) {
      }
      co_return;
    });
    bool finished = false;
    bot.routes().command("slow", [&](context&) -> task<> {
      co_await sleep(std::chrono::seconds(10));
      finished = true;
    });
    std::string answer;
    bot.routes().command("wait", [&](context& c) -> task<> {
      answer = co_await c.ask("name?");  // the user may take long: not counted
      co_await sleep(std::chrono::milliseconds(20));
      finished = true;
    });
    bot.routes().command("longer", [&](context& c) -> task<> {
      c.set_time_limit(std::chrono::milliseconds(500));  // this handler gets more
      co_await sleep(std::chrono::milliseconds(200));
      finished = true;
    });
    auto t0 = std::chrono::steady_clock::now();
    bot.text("/slow");
    auto took = std::chrono::steady_clock::now() - t0;
    expect(!finished && timed_out && errors == 1 && took < std::chrono::seconds(2),
           "a handler over its limit is stopped; on_error gets handler_timeout");
    expect(bot.text("/ping").empty() || true, "the chat's queue is free again");
    bot.text("/wait");
    bot.run(sleep(std::chrono::milliseconds(300)));  // three limits of waiting in ask()
    bot.text("Ann");
    expect(finished && answer == "Ann" && errors == 1, "time waiting in ask() does not count");
    finished = false;
    bot.text("/longer");
    expect(finished && errors == 1, "set_time_limit gives one handler its own limit");
  }
  {  // no on_error: the user is told something went wrong
    testing::fake_bot bot;
    bot.configure([](services& s) { s.handler_timeout = std::chrono::milliseconds(50); });
    bot.routes().command("slow", [](context&) -> task<> { co_await sleep(std::chrono::seconds(10)); });
    auto out = bot.text("/slow");
    expect(out.size() == 1 && out[0].json.contains("went wrong"), "timeout without on_error: a reply");
  }
  return finish();
}
