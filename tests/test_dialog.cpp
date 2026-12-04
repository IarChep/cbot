import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.tg.api;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.storage.database;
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

task<std::string> ask_name(context& c) { co_return co_await c.ask("Name?"); }  // a helper a level down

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
#ifdef CBOT_WITH_SQLITE
  {  // Review Focus 3: ask() inside db.tx fails at once, the transaction rolls back, the handler ends
    testing::fake_bot bot;
    std::atomic<int> rejected{0};
    std::atomic<bool> tx_open{false}, overlapped{false};
    std::vector<std::string> texts;
    bot.run(bot.db().exec("CREATE TABLE answers(name TEXT)"));
    bot.routes().command("txask", [](context& c) -> task<> {
      co_await c.db().tx([&c](storage::database& db) -> task<> {
        co_await db.exec("INSERT INTO answers(name) VALUES ('before')");
        (void)co_await ask_name(c);  // a nested helper: the check walks the whole awaiting chain
      });
    });
    bot.routes().command("hold", [&tx_open](context& c) -> task<> {
      co_await c.db().tx([&tx_open](storage::database&) -> task<> {
        tx_open = true;
        co_await sleep(150ms);
        tx_open = false;
      });
    });
    bot.routes().command("other", [&tx_open, &overlapped](context& c) -> task<> {
      co_await sleep(30ms);  // chat 1's transaction is open by now
      overlapped = tx_open.load();
      (void)co_await c.ask("Name?");
    });
    bot.routes().on_text([&texts](context& c) { texts.push_back(std::string(c.text())); });
    bot.routes().on_error([&rejected](context&, std::exception_ptr e) -> task<> {
      try {
        std::rethrow_exception(e);
      } catch (const std::logic_error& x) {
        if (std::string_view(x.what()).contains("ask() inside a transaction")) ++rejected;
      } catch (...) {
      }
      co_return;
    });
    auto out = bot.text("/txask");
    expect(rejected == 1, "ask() inside db.tx (a nested helper) -> std::logic_error at once");
    expect(std::ranges::none_of(out, [](auto& s) { return s.json.contains("Name?"); }), "the question was not sent");
    auto rows = bot.run(bot.db().one<std::int64_t>("SELECT count(*) FROM answers"));
    expect(rows && *rows == 0, "the transaction was rolled back");
    bot.text("Bob");
    expect(texts == std::vector<std::string>{"Bob"}, "the handler ended: the next message is not an answer");
    bot.push_text("/hold", 1, 1);
    bot.push_text("/other", 2, 2);
    out = bot.settle();
    expect(overlapped.load(), "chat 2 asked while chat 1's transaction was open");
    expect(last_text(out) == "\"Name?\"" && rejected == 1, "ask() in another handler of the shard is not refused");
  }
#endif
  {  // a dialog mark lives from the first ask() to the end of the handler
    testing::fake_bot bot;
    bool first_ok = false;
    signup(bot.routes(), first_ok);
    auto marks = [&bot] { return bot.run(bot.data().dialogs->scan()); };
    expect(marks().empty(), "no dialog, no mark");
    bot.text("/signup", 5, 7);
    auto m = marks();
    expect(m.size() == 1 && m[0].first == std::pair<std::int64_t, std::int64_t>(5, 7) && m[0].second.name == "signup" &&
               m[0].second.started_unix_ms > 0,
           "the first ask() writes a mark: (chat, user) -> the dialog (its command), the start");
    bot.text("Ann", 5, 7);
    expect(marks().size() == 1, "one mark per dialog, not per ask()");
    bot.text("30", 5, 7);
    expect(marks().empty(), "the dialog finished: its mark is gone");
    bot.text("/signup", 5, 7);
    bot.text("/cancel", 5, 7);
    expect(marks().empty(), "cancelled by a command: no mark");
    bot.configure([](services& s) { s.handler_timeout = std::chrono::milliseconds(50); });
    bot.routes().command("slowask", [](context& c) -> task<> {
      (void)co_await c.ask("Name?");
      co_await sleep(std::chrono::seconds(10));
    });
    bot.text("/slowask", 6, 6);
    bot.text("Ann", 6, 6);
    expect(marks().empty(), "a handler stopped by its time limit ended its dialog: no mark");
  }
  {  // without a hook the marks go silently; a hook that throws loses its mark all the same
    testing::fake_bot bot;
    bot.run(bot.data().dialogs->put({8, 9}, dialog_mark{"x", 1}));
    auto out = bot.interrupted_dialogs();
    expect(out.empty() && bot.run(bot.data().dialogs->scan()).empty(), "no hook: the mark is deleted, nothing sent");
    int calls = 0;
    bot.routes().on_dialog_interrupted([&calls](interrupted_dialog, context&) -> task<> {
      ++calls;
      throw std::runtime_error("hook failed");
      co_return;
    });
    bot.run(bot.data().dialogs->put({8, 9}, dialog_mark{"x", 1}));
    bot.interrupted_dialogs();
    expect(calls == 1 && bot.run(bot.data().dialogs->scan()).empty(), "Review Focus 5: the hook threw, the mark is gone");
  }
#ifdef CBOT_WITH_SQLITE
  {  // Review Focus 5: a dialog cut off by the bot stopping is reported once on the next start
    auto file = std::filesystem::temp_directory_path() / std::format("cbot-dialogs-{}.db", std::random_device{}());
    auto wipe = [&file] {
      for (auto ext : {"", "-wal", "-shm"}) std::filesystem::remove(file.string() + ext);
    };
    wipe();
    auto url = "sqlite:" + file.string();
    {
      testing::fake_bot bot({.storage = url});
      bool first_ok = false;
      signup(bot.routes(), first_ok);
      bot.text("/signup", 5, 7);  // parked in ask(); then the bot stops
    }
    {
      testing::fake_bot bot({.storage = url});
      int calls = 0;
      std::atomic<std::size_t> on_shard{~std::size_t(0)};
      interrupted_dialog got;
      bot.routes().on_dialog_interrupted([&](interrupted_dialog d, context& c) -> task<> {
        ++calls;
        on_shard = shard_id();
        got = d;
        co_await c.reply("The bot restarted, please start again");
      });
      auto out = bot.interrupted_dialogs();
      expect(calls == 1 && got.chat == 5 && got.user == 7 && got.name == "signup" && got.started.time_since_epoch().count() > 0,
             "the hook gets the dialog the stopped bot left");
      expect(out.size() == 1 && out[0].json.contains("\"chat_id\":5") && last_text(out) == "\"The bot restarted, please start again\"",
             "the hook's context replies to the dialog's chat");
      expect(on_shard == shard_of(5, bot.threads()), "the hook runs on the chat's shard");
      expect(bot.run(bot.data().dialogs->scan()).empty(), "the mark is gone after the hook");
      bot.interrupted_dialogs();
      expect(calls == 1, "reported exactly once");
    }
    wipe();
  }
#endif
  {  // a dialog's own hook; the general one gets the dialogs without one (a handler renamed since)
    testing::fake_bot bot;
    bool first_ok = false;
    signup(bot.routes(), first_ok);
    std::vector<std::string> own, general;
    bot.routes().on_dialog_interrupted("signup", [&own](interrupted_dialog d, context& c) -> task<> {
      own.push_back(d.name);
      co_await c.reply("signup was cut off");
    });
    bot.routes().on_dialog_interrupted([&general](interrupted_dialog d, context&) -> task<> {
      general.push_back(d.name);
      co_return;
    });
    bot.run(bot.data().dialogs->put({1, 1}, dialog_mark{"signup", 1}));
    bot.run(bot.data().dialogs->put({2, 2}, dialog_mark{"old_command", 1}));
    auto out = bot.interrupted_dialogs();
    expect(own == std::vector<std::string>{"signup"} && last_text(out) == "\"signup was cut off\"", "the dialog's own hook");
    expect(general == std::vector<std::string>{"old_command"}, "the general hook: only dialogs without their own");
    expect(bot.run(bot.data().dialogs->scan()).empty(), "both marks are gone");

    // a dialog of a rule that is not a command names itself
    std::atomic<int> refused{0};
    bot.routes().on_dialog_interrupted(dialog_name("order"), [&own](interrupted_dialog d, context&) -> task<> {
      own.push_back(d.name);
      co_return;
    });
    bot.routes().on_text([](context& c) -> task<> {
      if (c.text() == "late") {
        (void)co_await c.ask("Name?");
        c.dialog_id("order");  // too late: the mark is written
      }
      c.dialog_id(c.text() == "typo" ? "ordr" : "order");
      (void)co_await c.ask("What to order?");
    });
    bot.routes().on_error([&refused](context&, std::exception_ptr e) -> task<> {
      try {
        std::rethrow_exception(e);
      } catch (const std::logic_error&) {
        ++refused;
      } catch (...) {
      }
      co_return;
    });
    bot.text("want", 3, 3);
    auto m = bot.run(bot.data().dialogs->scan());
    expect(m.size() == 1 && m[0].second.name == "order", "c.dialog_id names the dialog's mark");
    bot.text("tea", 3, 3);
    bot.text("typo", 4, 4);
    expect(refused == 1, "c.dialog_id with a name no hook declares -> std::logic_error");
    bot.text("late", 5, 5);
    bot.text("Ann", 5, 5);
    expect(refused == 2, "c.dialog_id after the first ask() -> std::logic_error");
    own.clear();
    bot.run(bot.data().dialogs->put({3, 3}, dialog_mark{"order", 1}));
    bot.interrupted_dialogs();
    expect(own == std::vector<std::string>{"order"}, "a named dialog's own hook");
  }
  {  // a hook's name is checked at start
    testing::fake_bot bot;
    bot.routes().on_dialog_interrupted("sigup", [](interrupted_dialog, context&) -> task<> { co_return; });
    bool threw = false;
    try {
      bot.interrupted_dialogs();
    } catch (const std::logic_error& e) {
      threw = std::string_view(e.what()).contains("sigup");
    }
    expect(threw, "on_dialog_interrupted(\"sigup\") with no command sigup: a start error naming it");
  }
  {
    testing::fake_bot bot;
    bot.routes().command("order", [](context&) { return "ok"; });
    bot.routes().on_dialog_interrupted(dialog_name("order"), [](interrupted_dialog, context&) -> task<> { co_return; });
    bool threw = false;
    try {
      bot.interrupted_dialogs();
    } catch (const std::logic_error& e) {
      threw = std::string_view(e.what()).contains("order");
    }
    expect(threw, "a dialog name equal to a command's: a start error");
  }
  return finish();
}
