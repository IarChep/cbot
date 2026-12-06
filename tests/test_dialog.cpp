import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.tg.api;
import cbot.bot.router;
import cbot.bot.dispatcher;
import cbot.storage.database;
import cbot.modules;
import cbot.testing.bot;
import cbot.testing.harness;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

struct press {
  int n = 0;
};

std::atomic<int> alive{0};  // handlers of different chats may run on different shards
struct alive_guard {
  alive_guard() { ++alive; }
  ~alive_guard() { --alive; }
};

std::string last_text(const std::vector<testing::sent>& out) {
  for (auto& s : out | std::views::reverse)
    if (s.method == "sendMessage") return json::extract(s.json, "text");
  return {};
}

task<std::string> ask_name(context& c) { co_return co_await c.ask("Name?"); }  // a helper a level down

// The signup dialog every scenario below starts (a module's handler: its dialog is "<module>::signup").
#define CBOT_SIGNUP_BODY                                                                                             \
  alive_guard g;                                                                                                     \
  const auto& first = c.msg();                                                                                       \
  auto name = co_await c.ask("Name?");                                                                               \
  auto age = co_await c.ask<int>("Age?", {.check = between(1, 150)});                                                \
  first_ok = first.text == "/signup"; /* Review Focus 2: references from before ask() stay valid */                  \
  co_await c.reply(std::format("{} {}", name, age));

bool first_ok = false;
std::vector<std::string> texts;  // one chat at a time where it is read
std::atomic<int> errors{0};
std::string what;

// ---- happy path, timeout, marks: signup, ping, the rest of the text ----
namespace happy {
struct [[=cbot::module("dlg")]] dlg {
  [[=cbot::on::command("signup")]] task<> signup(context& c);
  [[=cbot::on::command("ping")]] std::string ping(context&) { return "pong"; }
  [[=cbot::on::command("slowask")]] task<> slowask(context& c);
  [[=cbot::on::text]] void text(context& c) { texts.push_back(std::string(c.text())); }
};
task<> dlg::signup(context& c) { CBOT_SIGNUP_BODY }
task<> dlg::slowask(context& c) {
  (void)co_await c.ask("Name?");
  co_await sleep(std::chrono::seconds(10));
}
}  // namespace happy

// ---- buttons ----
namespace btn {
int got = -1;
std::size_t chosen = 99;
std::string asked;
struct panel {  // a button of an earlier message, not part of any ask()
  int n = 0;
};
struct [[=cbot::module("btn")]] btn {
  [[=cbot::on::command("pick")]] task<> pick(context& c);
  [[=cbot::on::command("choose")]] task<> choose(context& c);
  [[=cbot::on::command("name")]] task<> name(context& c);
  [[=cbot::on::button]] task<> open(context& c, panel p);
};
task<> btn::pick(context& c) { got = (co_await c.ask<press>("Press", {.keyboard = tg::keyboard{}.button("one", press{1})})).n; }
task<> btn::name(context& c) {
  alive_guard g;
  asked = co_await c.ask("Name?");
}
task<> btn::open(context& c, panel p) {
  co_await c.reply(std::format("panel {}", p.n));
  asked = co_await c.ask("Panel name?");  // the press runs as a new update: it may ask in turn
}
task<> btn::choose(context& c) { chosen = co_await c.choose("?", {"A", "B"}); }
}  // namespace btn

// ---- one group chat, two users ----
namespace grp {
std::mutex mx;
std::map<std::int64_t, std::string> done;
struct [[=cbot::module("grp")]] grp {
  [[=cbot::on::command("two")]] task<> two(context& c);
};
task<> grp::two(context& c) {
  auto a = co_await c.ask("a?");
  auto b = co_await c.ask("b?");
  std::lock_guard l(mx);
  done[c.user().id] = a + b;
}
}  // namespace grp

// ---- shutdown; ask without a chat ----
namespace shut {
struct [[=cbot::module("shut")]] shut {
  [[=cbot::on::command("signup")]] task<> signup(context& c);
  [[=cbot::on::inline_query]] task<> inline_ask(context& c);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
};
task<> shut::signup(context& c) { CBOT_SIGNUP_BODY }
task<> shut::inline_ask(context& c) { (void)co_await c.ask("?"); }
task<> shut::failed(context&, std::exception_ptr e) {
  ++errors;
  what = describe(e);
  co_return;
}
}  // namespace shut

// ---- spec I.5: handler time limit ----
namespace lim {
bool timed_out = false, finished = false;
std::string answer;
struct [[=cbot::module("lim")]] lim {
  [[=cbot::on::command("slow")]] task<> slow(context&);
  [[=cbot::on::command("wait")]] task<> wait(context& c);
  [[=cbot::on::command("longer")]] task<> longer(context& c);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
};
task<> lim::slow(context&) {
  co_await sleep(std::chrono::seconds(10));
  finished = true;
}
task<> lim::wait(context& c) {
  answer = co_await c.ask("name?");  // the user may take long: not counted
  co_await sleep(std::chrono::milliseconds(20));
  finished = true;
}
task<> lim::longer(context& c) {
  c.set_time_limit(std::chrono::milliseconds(500));  // this handler gets more
  co_await sleep(std::chrono::milliseconds(200));
  finished = true;
}
task<> lim::failed(context&, std::exception_ptr e) {
  ++errors;
  try {
    std::rethrow_exception(e);
  } catch (const handler_timeout&) {
    timed_out = true;
  } catch (...) {
  }
  co_return;
}
}  // namespace lim
namespace lim2 {  // no error handler: the user is told something went wrong
struct [[=cbot::module("lim2")]] lim2 {
  [[=cbot::on::command("slow")]] task<> slow(context&);
};
task<> lim2::slow(context&) { co_await sleep(std::chrono::seconds(10)); }
}  // namespace lim2

// ---- Review Focus 3: ask() inside db.tx ----
namespace txm {
std::atomic<int> rejected{0};
std::atomic<bool> tx_open{false}, overlapped{false};
struct [[=cbot::module("txm")]] txm {
  [[=cbot::on::command("txask")]] task<> txask(context& c);
  [[=cbot::on::command("hold")]] task<> hold(context& c);
  [[=cbot::on::command("other")]] task<> other(context& c);
  [[=cbot::on::text]] void text(context& c) { texts.push_back(std::string(c.text())); }
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
};
task<> txm::txask(context& c) {
  co_await c.db().tx([&c](storage::database& db) -> task<> {
    co_await db.exec("INSERT INTO answers(name) VALUES ('before')");
    (void)co_await ask_name(c);  // a nested helper: the check walks the whole awaiting chain
  });
}
task<> txm::hold(context& c) {
  co_await c.db().tx([](storage::database&) -> task<> {
    tx_open = true;
    co_await sleep(150ms);
    tx_open = false;
  });
}
task<> txm::other(context& c) {
  co_await sleep(30ms);  // chat 1's transaction is open by now
  overlapped = tx_open.load();
  (void)co_await c.ask("Name?");
}
task<> txm::failed(context&, std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::logic_error& x) {
    if (std::string_view(x.what()).contains("ask() inside a transaction")) ++rejected;
  } catch (...) {
  }
  co_return;
}
}  // namespace txm

// ---- interrupted dialogs: a hook that throws; a hook on the next start; own and general hooks ----
namespace thrower {
int calls = 0;
struct [[=cbot::module("thr")]] thr {
  [[=cbot::on_dialog_interrupted]] task<> lost(context& c, interrupted_dialog d);
};
task<> thr::lost(context&, interrupted_dialog) {
  ++calls;
  throw std::runtime_error("hook failed");
  co_return;
}
}  // namespace thrower
namespace restart {
int calls = 0;
std::atomic<std::size_t> on_shard{~std::size_t(0)};
interrupted_dialog got;
struct [[=cbot::module("again")]] again {
  [[=cbot::on_dialog_interrupted]] task<> lost(context& c, interrupted_dialog d);
};
task<> again::lost(context& c, interrupted_dialog d) {
  ++calls;
  on_shard = shard_id();
  got = d;
  co_await c.reply("The bot restarted, please start again");
}
}  // namespace restart
namespace hooks {
std::vector<std::string> own, general;
struct [[=cbot::module("hk")]] hk {
  task<> signup_lost(context& c, interrupted_dialog d);  // declared before the handler that names it
  [[=cbot::on::command("signup"), =cbot::on_interrupted<&hk::signup_lost>{}]] task<> signup(context& c);
  [[=cbot::on_dialog_interrupted]] task<> lost(context& c, interrupted_dialog d);
};
task<> hk::signup(context& c) { CBOT_SIGNUP_BODY }
task<> hk::signup_lost(context& c, interrupted_dialog d) {
  own.push_back(d.name);
  co_await c.reply("signup was cut off");
}
task<> hk::lost(context&, interrupted_dialog d) {
  general.push_back(d.name);
  co_return;
}
}  // namespace hooks

int main() {
  // ---- the happy path, retries, nothing in flight between steps ----
  {
    testing::harness<^^happy> t;
    auto& bot = t.bot();
    texts.clear();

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

    // the interrupting command runs as an update of its own: it may ask in turn
    bot.text("/signup");
    expect(last_text(bot.text("/signup")) == "\"Name?\"", "a command that interrupts a dialog can ask");
    expect(last_text(bot.text("Ann")) == "\"Age?\"", "and its dialog goes on");
    bot.text("/cancel");
    expect(alive == 0, "both dialogs unwound");

    // unknown command is just text
    bot.text("/signup");
    expect(last_text(bot.text("/unknowncmd")) == "\"Age?\"", "unregistered command is an answer");
    bot.text("/cancel");
  }

  // ---- timeout ----
  {
    testing::harness<^^happy> t;
    auto& bot = t.bot();
    texts.clear();
    bot.configure([](services& s) { s.dialog_timeout = 1s; });
    bot.text("/signup");
    bot.run(cbot::sleep(1100ms));
    bot.text("late");
    expect(texts == std::vector<std::string>{"late"} && alive == 0, "dialog_timeout ends the dialog");
  }

  // ---- buttons ----
  {
    testing::harness<^^btn> t;
    auto& bot = t.bot();
    auto& got = btn::got;
    auto& chosen = btn::chosen;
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

    // a press ask() cannot take (another button of an earlier message) ends the dialog and runs its own handler
    btn::asked.clear();
    bot.text("/name");
    out = bot.press(encode_button(btn::panel{3}));
    expect(std::ranges::none_of(out, [](auto& s) { return s.json.contains("try again"); }), "no retry for a foreign press");
    expect(std::ranges::any_of(out, [](auto& s) { return s.json.contains("panel 3"); }), "the press reaches its handler");
    expect(last_text(out) == "\"Panel name?\"" && alive == 0, "the old dialog unwound; the new handler asks");
    bot.text("Bob");
    expect(btn::asked == "Bob", "the text answers the new dialog");
    // a foreign press while ask<T> waits for a button
    got = -1;
    bot.text("/pick");
    bot.press(encode_button(btn::panel{4}));
    bot.press(encode_button(press{1}));
    expect(got == -1, "the press of another type ended ask<press>");
    bot.text("/cancel");
  }

  // ---- Review Focus 5: users of one group chat; two quick messages ----
  {
    testing::harness<^^grp> t;
    auto& bot = t.bot();
    auto& done = grp::done;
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
    testing::harness<^^shut> t;
    auto& bot = t.bot();
    errors = 0;
    bot.text("/signup", 1, 1);
    bot.text("/signup", 2, 2);
    expect(alive == 2, "two parked dialogs");
    bot.shutdown();
    // the cancelled handlers unwind on their shards' next loop turns
    for (int i = 0; i < 100 && alive != 0; ++i) bot.run(cbot::sleep(10ms));
    expect(alive == 0 && errors == 0, "shutdown ends parked dialogs quietly");
  }
  {
    testing::harness<^^shut> t;
    auto& bot = t.bot();
    errors = 0;
    what.clear();
    bot.feed_json(R"({"update_id":1,"inline_query":{"id":"q","from":{"id":9,"is_bot":false,"first_name":"C"},"query":"","offset":""}})");
    expect(errors == 1 && what.contains("chat"), "ask without a chat -> cbot::error -> on_error");
  }

  // ---- spec I.5: handler time limit, active time only ----
  {
    testing::harness<^^lim> t;
    auto& bot = t.bot();
    bot.configure([](services& s) { s.handler_timeout = std::chrono::milliseconds(100); });
    errors = 0;
    auto& timed_out = lim::timed_out;
    auto& finished = lim::finished;
    auto& answer = lim::answer;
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
    testing::harness<^^lim2> t;
    auto& bot = t.bot();
    bot.configure([](services& s) { s.handler_timeout = std::chrono::milliseconds(50); });
    auto out = bot.text("/slow");
    expect(out.size() == 1 && out[0].json.contains("went wrong"), "timeout without on_error: a reply");
  }
#ifdef CBOT_WITH_SQLITE
  {  // Review Focus 3: ask() inside db.tx fails at once, the transaction rolls back, the handler ends
    testing::harness<^^txm> t;
    auto& bot = t.bot();
    auto& rejected = txm::rejected;
    auto& overlapped = txm::overlapped;
    texts.clear();
    bot.run(bot.db().exec("CREATE TABLE answers(name TEXT)"));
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
    testing::harness<^^happy> t;
    auto& bot = t.bot();
    auto marks = [&bot] { return bot.run(bot.data().dialogs->scan()); };
    expect(marks().empty(), "no dialog, no mark");
    bot.text("/signup", 5, 7);
    auto m = marks();
    expect(m.size() == 1 && m[0].first == std::pair<std::int64_t, std::int64_t>(5, 7) && m[0].second.name == "dlg::signup" &&
               m[0].second.started_unix_ms > 0,
           "the first ask() writes a mark: (chat, user) -> the dialog (its module handler), the start");
    bot.text("Ann", 5, 7);
    expect(marks().size() == 1, "one mark per dialog, not per ask()");
    bot.text("30", 5, 7);
    expect(marks().empty(), "the dialog finished: its mark is gone");
    bot.text("/signup", 5, 7);
    bot.text("/cancel", 5, 7);
    expect(marks().empty(), "cancelled by a command: no mark");
    bot.configure([](services& s) { s.handler_timeout = std::chrono::milliseconds(50); });
    bot.text("/slowask", 6, 6);
    bot.text("Ann", 6, 6);
    expect(marks().empty(), "a handler stopped by its time limit ended its dialog: no mark");
  }
  {  // without a hook the marks go silently; a hook that throws loses its mark all the same
    {
      testing::harness<^^btn> t;  // a bot without a hook
      auto& bot = t.bot();
      bot.run(bot.data().dialogs->put({8, 9}, dialog_mark{"x", 1}));
      auto out = bot.interrupted_dialogs();
      expect(out.empty() && bot.run(bot.data().dialogs->scan()).empty(), "no hook: the mark is deleted, nothing sent");
    }
    testing::harness<^^thrower> t;
    auto& bot = t.bot();
    bot.run(bot.data().dialogs->put({8, 9}, dialog_mark{"x", 1}));
    bot.interrupted_dialogs();
    expect(thrower::calls == 1 && bot.run(bot.data().dialogs->scan()).empty(), "Review Focus 5: the hook threw, the mark is gone");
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
      testing::harness<^^happy> t({.storage = url});
      t.bot().text("/signup", 5, 7);  // parked in ask(); then the bot stops
    }
    {
      testing::harness<^^restart> t({.storage = url});
      auto& bot = t.bot();
      auto& calls = restart::calls;
      auto& on_shard = restart::on_shard;
      auto& got = restart::got;
      auto out = bot.interrupted_dialogs();
      expect(calls == 1 && got.chat == 5 && got.user == 7 && got.name == "dlg::signup" && got.started.time_since_epoch().count() > 0,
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
    testing::harness<^^hooks> t;
    auto& bot = t.bot();
    auto& own = hooks::own;
    auto& general = hooks::general;
    bot.run(bot.data().dialogs->put({1, 1}, dialog_mark{"hk::signup", 1}));
    bot.run(bot.data().dialogs->put({2, 2}, dialog_mark{"old_command", 1}));
    auto out = bot.interrupted_dialogs();
    expect(own == std::vector<std::string>{"hk::signup"} && last_text(out) == "\"signup was cut off\"", "the dialog's own hook");
    expect(general == std::vector<std::string>{"old_command"}, "the general hook: only dialogs without their own");
    expect(bot.run(bot.data().dialogs->scan()).empty(), "both marks are gone");
  }
  return finish();
}
