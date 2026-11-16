import std;
import cbot.prelude;
import cbot.storage.memory;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot::prelude;
using namespace std::chrono_literals;
using cbot::bot::F;

tg::update msg(std::int64_t user, std::string text, std::string chat_type = "private", std::int64_t chat = 5) {
  tg::update u;
  tg::message m;
  m.message_id = 1;
  m.chat.id = chat;
  m.chat.type = std::move(chat_type);
  m.from = tg::user{user, false, "U"};
  m.text = std::move(text);
  u.message = std::move(m);
  return u;
}

int main() {
  cbot::net::event_loop loop;
  cbot::testing::fake_transport ft;
  tg::api api("T", ft.make());
  api.limits.enabled = false;

  // ---- jobs ----
  {
    cbot::bot::jobs jq;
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
    loop.run(sleep(115ms));
    expect(once == 1, "run_once fires once");
    expect(rep >= 4, std::format("run_repeating fires repeatedly ({})", rep));
    expect(failing >= 4, "a throwing repeating job keeps running");
    expect(jq.cancel(id), "cancel known job");
    auto before = rep;
    loop.run(sleep(60ms));
    expect(rep == before, "cancelled job stops");
    expect(!jq.cancel(9999), "cancel unknown job");

    using namespace std::chrono;
    auto noon = sys_days{2026y / 11 / 16} + 12h;
    expect(cbot::bot::next_daily(noon, 13h) == noon + 1h, "next_daily later today");
    expect(cbot::bot::next_daily(noon, 9h) == noon + 21h, "next_daily tomorrow");
  }

  // ---- filters ----
  {
    auto run = [&](const auto& f, tg::update u) {
      context c(api, std::move(u), "{}");
      return f(c);
    };
    expect(run(F::text(), msg(1, "hi")), "F::text");
    expect(run(F::text_is("hi") && F::private_chat(), msg(1, "hi")), "F && F");
    expect(!run(F::text_is("hi") && F::group_chat(), msg(1, "hi")), "F && F false");
    expect(run(F::text_starts_with("!") || F::text_contains("bot"), msg(1, "my bot")), "F || F");
    expect(run(!F::group_chat(), msg(1, "x")), "!F");
    expect(run(F::regex(R"(^\d{3}$)"), msg(1, "123")) && !run(F::regex(R"(^\d{3}$)"), msg(1, "12a")), "F::regex");
    expect(run(F::group_chat(), msg(1, "x", "supergroup", -100)), "F::group_chat supergroup");
    expect(run(F::from(7), msg(7, "x")) && !run(F::from(7), msg(8, "x")), "F::from");

    router r;
    std::string hit;
    r.when(F::text_starts_with("!") && F::private_chat(), [&](context& c) -> task<> {
      hit = std::string(c.text());
      co_return;
    });
    context c(api, msg(1, "!go"), "{}");
    loop.run(r.dispatch(c));
    expect(hit == "!go", "filters plug into router::when");
  }

  // ---- deep links ----
  {
    expect(cbot::bot::deep_link("my_bot", "ref-42_x") == "https://t.me/my_bot?start=ref-42_x", "deep_link");
    expect_throws<std::invalid_argument>([] { cbot::bot::deep_link("b", "bad payload!"); }, "deep_link validates payload");
    expect_throws<std::invalid_argument>([] { cbot::bot::deep_link("b", std::string(65, 'a')); }, "deep_link max 64");
  }

  // ---- command descriptions -> setMyCommands ----
  {
    router r;
    r.command("ping", "Проверить задержку", [](context&) -> task<> { co_return; });
    r.command("hidden", [](context&) -> task<> { co_return; });
    ft.replies.emplace_back(R"({"ok":true,"result":true})");
    loop.run(r.publish_commands(api));
    auto& req = ft.requests.back();
    expect(req.target == "/botT/setMyCommands" && req.body.contains(R"("command":"ping")") &&
               req.body.contains("Проверить задержку") && !req.body.contains("hidden"),
           std::format("publish_commands: {}", req.body));
  }

  // ---- on_error ----
  {
    router r;
    std::string seen;
    r.on_text([](context&) -> task<> {
      throw std::runtime_error("handler broke");
      co_return;
    });
    r.on_error([&](context& c, std::exception_ptr e) -> task<> {
      seen = std::format("{}: {}", c.text(), cbot::bot::describe(e));
      co_return;
    });
    context c(api, msg(1, "x"), "{}");
    loop.run(r.dispatch(c));
    expect(seen == "x: handler broke", std::format("on_error receives the failure: {}", seen));
  }

  // ---- antiflood ----
  {
    router r;
    int handled = 0, dropped = 0;
    r.use(cbot::bot::antiflood(1.0, 2, [&](context&) -> task<> {
      ++dropped;
      co_return;
    }));
    r.on_text([&](context&) -> task<> {
      ++handled;
      co_return;
    });
    for (int i = 0; i < 3; ++i) {
      context c(api, msg(1, "spam"), "{}");
      loop.run(r.dispatch(c));
    }
    context other(api, msg(2, "hi"), "{}");
    loop.run(r.dispatch(other));
    expect(handled == 3 && dropped == 1, std::format("antiflood: burst 2 per user ({} handled, {} dropped)", handled, dropped));
  }

  // ---- i18n ----
  {
    cbot::bot::i18n tr("en");
    tr.add("en", "hello", "Hello, {}!").add("ru", "hello", "Привет, {}!");
    tr.load_json("ru", R"({"bye":"Пока"})");
    tg::update ru = msg(1, "x");
    ru.message->from->language_code = "ru-RU";
    context cru(api, std::move(ru), "{}");
    context cen(api, msg(1, "x"), "{}");
    expect(tr(cru, "hello", "Ann") == "Привет, Ann!", "i18n by user language (region stripped)");
    expect(tr(cen, "hello", "Ann") == "Hello, Ann!", "i18n default language");
    expect(tr(cru, "bye") == "Пока", "i18n load_json");
    expect(tr(cen, "bye") == "bye", "i18n missing key falls back to the key");
  }
  return finish();
}
