import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.tg.api;
import cbot.bot.router;
import cbot.bot.antiflood;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

struct reminder {
  std::int64_t chat = 0;
  std::string text;
};
struct boom {
  int x = 0;
};
struct job_owner_t {};

int main() {
  // ---- jobs ----
  {
    testing::fake_bot bot({.threads = 1});  // for its event loop
    auto& loop = bot.loop();
    cbot::jobs_t jq;
    int once = 0, rep = 0, failing = 0;
    jq.run_once(20ms, [&]() -> task<> {
      ++once;
      co_return;
    });
    auto id = jq.run_repeating(20ms, [&]() -> task<> {
      ++rep;
      co_return;
    });
    jq.run_repeating(20ms, [&]() -> task<> {
      ++failing;
      throw std::runtime_error("job failed");
      co_return;
    });
    loop.run(cbot::sleep(115ms));
    expect(once == 1, "run_once fires once");
    expect(rep >= 4, std::format("run_repeating fires repeatedly ({})", rep));
    expect(failing >= 4, "a throwing repeating job keeps running");
    expect(jq.cancel(id), "cancel known job");
    auto before = rep;
    loop.run(cbot::sleep(60ms));
    expect(rep == before, "cancelled job stops");
    expect(!jq.cancel(9999), "cancel unknown job");

    using namespace std::chrono;
    auto noon = sys_days{2026y / 11 / 16} + 12h;
    expect(cbot::next_daily(noon, 13h) == noon + 1h, "next_daily later today");
    expect(cbot::next_daily(noon, 9h) == noon + 21h, "next_daily tomorrow");
  }

  // ---- filters ----
  {
    std::vector<std::string> hits;
    auto check = [&](predicate p, std::string text, std::int64_t user = 1, std::int64_t chat = 5) {
      testing::fake_bot b({.threads = 1});  // its loop() is one thread's
      bool hit = false;
      b.routes().on(std::move(p), [&](context&) { hit = true; });
      b.text(std::move(text), chat, user);
      return hit;
    };
    expect(check(F::text(), "hi"), "F::text");
    expect(check(F::text_is("hi") && F::private_chat(), "hi"), "F && F");
    expect(!check(F::text_is("hi") && F::group_chat(), "hi"), "F && F false");
    expect(check(F::text_starts_with("!") || F::text_contains("bot"), "my bot"), "F || F");
    expect(check(!F::group_chat(), "x"), "!F");
    expect(check(F::regex(R"(^\d{3}$)"), "123") && !check(F::regex(R"(^\d{3}$)"), "12a"), "F::regex");
    expect(check(F::group_chat(), "x", 1, -100), "F::group_chat supergroup");
    expect(check(F::from(7), "x", 7) && !check(F::from(7), "x", 8), "F::from");
    expect(check(predicate(), "x"), "default predicate is always true");
  }

  // ---- deep links ----
  {
    expect(cbot::deep_link("my_bot", "ref-42_x") == "https://t.me/my_bot?start=ref-42_x", "deep_link");
    expect_throws<std::invalid_argument>([] { cbot::deep_link("b", "bad payload!"); }, "deep_link validates payload");
    expect_throws<std::invalid_argument>([] { cbot::deep_link("b", std::string(65, 'a')); }, "deep_link max 64");
  }

  // ---- command descriptions -> setMyCommands ----
  {
    testing::fake_bot b({.threads = 1});  // its loop() is one thread's
    router r;
    r.command("ping", "Проверить задержку", [](context&) {});
    r.command("hidden", [](context&) {});
    b.routes().include(std::move(r));
    b.loop().run(b.routes().publish_commands(b.env().api));
    auto out = b.settle();
    expect(out.size() == 1 && out[0].method == "setMyCommands" && out[0].json.contains(R"("command":"ping")") &&
               out[0].json.contains("Проверить задержку") && !out[0].json.contains("hidden"),
           "publish_commands (through include)");
  }

  // ---- on_error ----
  {
    testing::fake_bot b({.threads = 1});  // its loop() is one thread's
    std::string seen;
    b.routes().on_text([](context&) -> task<> {
      throw std::runtime_error("handler broke");
      co_return;
    });
    b.routes().on_error([&](context& c, std::exception_ptr e) -> task<> {
      seen = std::format("{}: {}", c.text(), cbot::describe(e));
      co_return;
    });
    b.text("x");
    expect(seen == "x: handler broke", std::format("on_error receives the failure: {}", seen));
  }

  // ---- antiflood ----
  {
    testing::fake_bot b({.threads = 1});  // its loop() is one thread's
    int handled = 0, dropped = 0;
    b.routes().use(cbot::antiflood(1.0, 2, [&](context&) -> task<> {
      ++dropped;
      co_return;
    }));
    b.routes().on_text([&](context&) { ++handled; });
    for (int i = 0; i < 3; ++i) b.text("spam");
    b.text("hi", 2, 2);
    expect(handled == 3 && dropped == 1, std::format("antiflood: burst 2 per user ({} handled, {} dropped)", handled, dropped));
  }
  {
    testing::fake_bot b({.threads = 1});  // its loop() is one thread's
    cbot::antiflood flood(1000.0, 1);  // a bucket refills in 1 ms
    b.routes().use(flood);
    b.routes().on_text([](context&) {});
    for (int user = 1; user <= 300; ++user) b.push_text("x", user, user);
    b.settle();
    b.loop().run(cbot::sleep(10ms));
    b.text("x", 999, 999);
    expect(flood.tracked_users() <= 1, std::format("antiflood forgets refilled buckets ({} users)", flood.tracked_users()));
  }

  // ---- i18n ----
  {
    cbot::i18n tr("en");
    tr.add("en", "hello", "Hello, {}!").add("ru", "hello", "Привет, {}!");
    tr.load_json("ru", R"({"bye":"Пока"})");
    expect(tr.tr("ru-RU", "hello", "Ann") == "Привет, Ann!", "i18n by language (region stripped)");
    expect(tr.tr("", "hello", "Ann") == "Hello, Ann!", "i18n default language");
    expect(tr.tr("ru", "bye") == "Пока", "i18n load_json");
    expect(tr.tr("en", "bye") == "bye", "i18n missing key falls back to the key");
    expect(tr.tr("de", "cbot.retry") == "That doesn't look right, please try again.", "built-in texts, English fallback");
  }
  // ---- persistent typed jobs ----
  {
    testing::fake_bot b({.threads = 1});  // its loop() is one thread's
    auto& loop = b.loop();
    auto& store = *b.data().jobs;
    cbot::jobs_t j;
    job_owner_t owner;
    std::vector<std::string> got;
    j.on<reminder>([&](job_owner_t&, reminder r) -> task<> {
      got.push_back(r.text);
      co_return;
    });
    j.on<boom>([](job_owner_t&, boom) -> task<> {
      throw std::runtime_error("job broke");
      co_return;
    });
    expect_throws<cbot::error>([&] { (void)j.after(1s, reminder{1, "x"}); }, "after() before start");
    expect_throws<std::logic_error>([&] { j.on<reminder>([](job_owner_t&, reminder) -> task<> { co_return; }); },
                                    "one handler per type");
    loop.run(store.put("old", cbot::job_record{"reminder", cbot::json::raw_json{R"({"chat":1,"text":"overdue"})"}, 1}));
    loop.run(store.put("alien", cbot::job_record{"nobody::knows", cbot::json::raw_json{"{}"}, 1}));
    loop.run(j.start(owner, store));
    loop.run(cbot::sleep(30ms));
    expect(got == std::vector<std::string>{"overdue"}, "a job overdue while stopped runs at start");
    expect(!loop.run(store.get("old")), "done job removed");
    expect(loop.run(store.get("alien")).has_value(), "job of an unknown type is kept");

    auto id = loop.run(j.after(1s, reminder{1, "tea"}));
    expect(id.size() == 16 && loop.run(store.get(id)).has_value(), "after() stores the job under a 16-hex id");
    auto never = loop.run(j.after(1s, reminder{1, "never"}));
    expect(loop.run(j.cancel(never)), "cancel -> true");
    expect(!loop.run(j.cancel(never)), "second cancel -> false");
    loop.run(cbot::sleep(1300ms));
    expect(got.size() == 2 && got[1] == "tea" && !loop.run(store.get(id)), "after(1s) runs once, then removed");

    auto bad = loop.run(j.after(0s, boom{1}));
    loop.run(cbot::sleep(30ms));
    expect(!loop.run(store.get(bad)), "a throwing job is logged and removed");

    // a restart: another jobs_t over the same storage picks up what is pending
    loop.run(store.put("pending", cbot::job_record{"reminder", cbot::json::raw_json{R"({"chat":1,"text":"restart"})"}, 1}));
    cbot::jobs_t again;
    again.on<reminder>([&](job_owner_t&, reminder r) -> task<> {
      got.push_back("again:" + r.text);
      co_return;
    });
    loop.run(again.start(owner, store));
    loop.run(cbot::sleep(30ms));
    expect(got.back() == "again:restart", "pending job survives a restart");
  }
  return finish();
}
