// The bot from the spec's "Зачем" section, on modules (phase 5: the only way to handle updates). It
// must compile; the handlers are exercised on the test bench (a real run needs a token and the network).
import std;
import cbot;
import cbot.json;
import cbot.testing;
import cbot.testing.bot;
import cbot.testing.harness;
using namespace cbot;

namespace ex {

struct [[=cbot::module("example")]] example {
  [[=cbot::on::command("start", "Что умеет бот")]] task<> start(context& c);
  [[=cbot::on::command("signup", "Регистрация")]] task<> signup(context& c);
  [[=cbot::on::text]] std::string echo(context& c) { return std::string(c.text()); }  // эхо: вернул строку — она отправлена
};

task<> example::start(context& c) { co_await c.reply(std::format("Привет, {}!", c.user().first_name)); }

task<> example::signup(context& c) {
  auto name = co_await c.ask("Как вас зовут?");
  auto age = co_await c.ask<int>("Сколько вам лет?", {.check = between(1, 150)});
  co_await c.db().exec("INSERT INTO users(id, name, age) VALUES(?, ?, ?)", c.user().id, name, age);
  co_await c.reply(std::format("Готово: {}, {}", name, age));
}

}  // namespace ex

[[maybe_unused]] int real_main() {
  return cbot::bot<^^ex>(load_config()).run();  // config.json + CBOT_TOKEN
}

int main() {
  testing::harness<^^ex> t({.threads = 1});
  auto& b = t.bot();
  b.run(b.db().exec("CREATE TABLE users(id INTEGER, name TEXT, age INTEGER)"));
  auto last = [](const std::vector<testing::sent>& out) {
    return out.empty() ? std::string() : json::extract(out.back().json, "text");
  };
  expect(last(t.user(1).send("/start")) == "\"Привет, User1!\"", "start");
  t.user(1).send("/signup");
  t.user(1).send("Ann");
  expect(last(t.user(1).send("30")) == "\"Готово: Ann, 30\"", "signup dialog");
  expect(b.run(b.db().one<std::string>("SELECT name FROM users WHERE age = ?", 30)) == "Ann", "row stored");
  expect(last(t.user(1).send("echo me")) == "\"echo me\"", "echo");
  return finish();
}
