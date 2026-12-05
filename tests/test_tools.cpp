import std;
import cbot.error;
import cbot.json;
import cbot.core;
import cbot.tg.api;
import cbot.bot.router;
import cbot.modules;
import cbot.testing.bot;
import cbot.testing.harness;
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
// ---- the modules of the sections below ----
namespace menu {
struct [[=cbot::module("menu")]] menu {
  [[=cbot::on::command("ping", "Проверить задержку")]] void ping(context&) {}
  [[=cbot::on::command("hidden")]] void hidden(context&) {}
};
}  // namespace menu
namespace fail {
std::string g_seen;
struct [[=cbot::module("fail")]] fail {
  [[=cbot::on::text]] task<> text(context&);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
};
task<> fail::text(context&) {
  throw std::runtime_error("handler broke");
  co_return;
}
task<> fail::failed(context& c, std::exception_ptr e) {
  g_seen = std::format("{}: {}", c.text(), cbot::describe(e));
  co_return;
}
}  // namespace fail

int main() {
  // ---- daily schedule (closure jobs are gone: plan 5a; daily() is tested in test_jobs) ----
  {
    using namespace std::chrono;
    auto noon = sys_days{2026y / 11 / 16} + 12h;
    expect(cbot::next_daily(noon, 13h) == noon + 1h, "next_daily later today");
    expect(cbot::next_daily(noon, 9h) == noon + 21h, "next_daily tomorrow");
  }

  // ---- deep links ----
  {
    expect(cbot::deep_link("my_bot", "ref-42_x") == "https://t.me/my_bot?start=ref-42_x", "deep_link");
    expect_throws<std::invalid_argument>([] { cbot::deep_link("b", "bad payload!"); }, "deep_link validates payload");
    expect_throws<std::invalid_argument>([] { cbot::deep_link("b", std::string(65, 'a')); }, "deep_link max 64");
  }

  // ---- command descriptions -> setMyCommands ----
  {
    testing::harness<^^menu> t({.threads = 1});
    auto out = t.publish_commands();
    expect(out.size() == 1 && out[0].method == "setMyCommands" && out[0].json.contains(R"("command":"ping")") &&
               out[0].json.contains("Проверить задержку") && !out[0].json.contains("hidden"),
           "publish_commands: the modules' commands with a description");
  }

  // ---- on_error ----
  {
    testing::harness<^^fail> t({.threads = 1});
    auto& seen = fail::g_seen;
    t.user(1).send("x");
    expect(seen == "x: handler broke", std::format("on_error receives the failure: {}", seen));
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
    j.on_job<reminder>([&](reminder r) -> task<> {
      got.push_back(r.text);
      co_return;
    });
    j.on_job<boom>([](boom) -> task<> {
      throw std::runtime_error("job broke");
      co_return;
    });
    expect_throws<cbot::error>([&] { (void)j.after(1s, reminder{1, "x"}); }, "after() before start");
    {  // registering a type again replaces its handler (two on::job for one type: a compile error, test job_two_handlers)
      cbot::jobs_t k;
      int which = 0;
      k.on_job<boom>([&](boom) -> task<> {
        which = 1;
        co_return;
      });
      k.on_job<boom>([&](boom) -> task<> {
        which = 2;
        co_return;
      });
      loop.run(k.start(owner, store));
      loop.run(store.put("twice", cbot::job_record{std::string(cbot::json::qualified_name<boom>()), cbot::json::raw_json{R"({"x":0})"}, 1}));
      loop.run(k.resume_stored());
      loop.run(cbot::sleep(30ms));
      expect(which == 2, "on_job again: the newer handler runs");
      loop.run(k.close());
    }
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
    again.on_job<reminder>([&](reminder r) -> task<> {
      got.push_back("again:" + r.text);
      co_return;
    });
    loop.run(again.start(owner, store));
    loop.run(cbot::sleep(30ms));
    expect(got.back() == "again:restart", "pending job survives a restart");
  }
  return finish();
}
