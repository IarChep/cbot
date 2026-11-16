import std;
import cbot.net;
import cbot.tg.api;
import cbot.bot.router;
import cbot.bot.antiflood;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using net::task;

int main() {
  // ---- jobs ----
  {
    testing::fake_bot bot;  // for its event loop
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
    loop.run(net::sleep(115ms));
    expect(once == 1, "run_once fires once");
    expect(rep >= 4, std::format("run_repeating fires repeatedly ({})", rep));
    expect(failing >= 4, "a throwing repeating job keeps running");
    expect(jq.cancel(id), "cancel known job");
    auto before = rep;
    loop.run(net::sleep(60ms));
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
      testing::fake_bot b;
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
    testing::fake_bot b;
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
    testing::fake_bot b;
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
    testing::fake_bot b;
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
  return finish();
}
