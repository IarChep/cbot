// The bot from the spec's "Зачем" section, as written there. It must compile; the handlers are
// exercised on a fake_bot (a real run needs a token and the network).
import cbot;
import cbot.json;
import cbot.testing.bot;
import cbot.testing;
using namespace cbot;

void setup(router& b) {
  b.command("start", "Что умеет бот", [](context& c) -> task<> {
    co_await c.reply(std::format("Привет, {}!", c.user().first_name));
  });

  b.command("signup", "Регистрация", [](context& c) -> task<> {
    auto name = co_await c.ask("Как вас зовут?");
    auto age  = co_await c.ask<int>("Сколько вам лет?", {.check = between(1, 150)});
    co_await c.db().exec("INSERT INTO users(id, name, age) VALUES(?, ?, ?)", c.user().id, name, age);
    co_await c.reply(std::format("Готово: {}, {}", name, age));
  });

  b.on_text([](context& c) { return c.text(); });   // эхо: вернул строку — она отправлена
}

[[maybe_unused]] int real_main() {
  bot b(load_config());                      // config.json + CBOT_TOKEN; или bot b("123:TOKEN")
  setup(b);
  return b.run();
}

int main() {
  testing::fake_bot b;
  setup(b.routes());
  b.loop().run(b.db().exec("CREATE TABLE users(id INTEGER, name TEXT, age INTEGER)"));
  auto last = [](const std::vector<testing::sent>& out) {
    return out.empty() ? std::string() : json::extract(out.back().json, "text");
  };
  expect(last(b.text("/start")) == "\"Привет, User1!\"", "start");
  b.text("/signup");
  b.text("Ann");
  expect(last(b.text("30")) == "\"Готово: Ann, 30\"", "signup dialog");
  expect(b.loop().run(b.db().one<std::string>("SELECT name FROM users WHERE age = ?", 30)) == "Ann", "row stored");
  expect(last(b.text("echo me")) == "\"echo me\"", "echo");
  return finish();
}
