import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.tg.api;
import cbot.bot.router;
import cbot.modules;
import cbot.testing.bot;
import cbot.testing.harness;
import cbot.testing;

using namespace cbot;
using cbot::task;

struct vote {
  int delta = 0;
};
struct other_cb {
  int x = 0;
};
struct profile {
  std::string nick;
  int level = 0;
};

const testing::sent* find(const std::vector<testing::sent>& out, std::string_view method) {
  auto it = std::ranges::find(out, method, &testing::sent::method);
  return it == out.end() ? nullptr : &*it;
}

// The handlers the context checks run in: /t and an inline query do what g_body says; any callback is
// answered "ok".
namespace api_mod {
std::function<task<>(context&)> g_body;
struct [[=cbot::module("api")]] api {
  [[=cbot::on::command("t")]] task<> t(context& c) { return g_body(c); }
  [[=cbot::on::inline_query]] task<> q(context& c) { return g_body(c); }
  [[=cbot::on::update(&tg::update::callback_query)]] task<> cb(context& c);
};
task<> api::cb(context& c) { co_await c.answer("ok"); }
}  // namespace api_mod

// Middleware order and short-circuit: two everywhere middlewares by priority around a text handler.
namespace mw_mod {
std::vector<std::string> g_trace;
bool g_stop = false;
struct [[=cbot::module("mw_a"), =cbot::priority(1)]] a {
  [[=cbot::on::middleware(cbot::everywhere)]] task<> around(context& c, next n);
};
struct [[=cbot::module("mw_b")]] b {
  [[=cbot::on::middleware(cbot::everywhere)]] task<> around(context& c, next n);
  [[=cbot::on::text]] void h(context&) { g_trace.push_back("h"); }
};
task<> a::around(context&, next n) {
  g_trace.push_back("a>");
  co_await n();
  g_trace.push_back("<a");
}
task<> b::around(context&, next n) {
  g_trace.push_back("b>");
  if (!g_stop) co_await n();
}
}  // namespace mw_mod

int main() {
  {
  testing::harness<^^api_mod> t;
  auto& bot = t.bot();
  auto& body = api_mod::g_body;  // what the next /t does

  auto run = [&](std::function<task<>(context&)> f, std::string text = "/t") {
    body = std::move(f);
    return bot.text(text, 5, 3);
  };

  // getters
  run([](context& c) -> task<> {
    expect(c.text() == "/t" && c.user().id == 3 && c.chat_id() == 5 && c.kind() == "message", "text/user/chat_id/kind");
    expect(c.command() == "t" && c.args().empty(), "command parsed once");
    co_return;
  });
  body = [](context& c) -> task<> {
    expect(!c.has_chat() && c.has_user(), "inline query: user, no chat");
    expect_throws<cbot::error>([&] { (void)c.chat_id(); }, "chat_id() without a chat throws");
    expect_throws<cbot::error>([&] { (void)c.msg(); }, "msg() without a message throws");
    co_return;
  };
  bot.feed_json(R"({"update_id":1,"inline_query":{"id":"q","from":{"id":9,"is_bot":false,"first_name":"C"},"query":"","offset":""}})");

  // markup
  auto out = run([](context& c) -> task<> {
    co_await c.reply("hi", tg::reply_keyboard{}.button("A").row().contact("Tel").resize());
  });
  expect(out.size() == 1 && out[0].json.contains(R"("keyboard":[[{"text":"A"}],[{"text":"Tel","request_contact":true}]])") &&
             out[0].json.contains(R"("resize_keyboard":true)"),
         "reply_keyboard: " + (out.empty() ? std::string() : out[0].json));
  out = run([](context& c) -> task<> { co_await c.reply("x", tg::remove_keyboard()); });
  expect(out.size() == 1 && out[0].json.contains(R"("remove_keyboard":true)"), "remove_keyboard");
  out = run([](context& c) -> task<> { co_await c.reply("x", tg::keyboard{}.button("-1", vote{-1})); });
  expect(out.size() == 1 && testing::callback_data(out[0]) == std::vector{encode_button(vote{-1})}, "inline keyboard, typed data");

  // quote, copy_to, reply(params)
  std::int64_t quoted = 0;
  out = run([&](context& c) -> task<> {
    quoted = c.msg().message_id;
    co_await c.quote("x");
  });
  expect(out[0].json.contains(std::format(R"("reply_parameters":{{"message_id":{}}})", quoted)), "quote: this message's id");
  out = run([&](context& c) -> task<> {
    quoted = c.msg().message_id;
    co_await c.copy_to(9);
  });
  expect(out.size() == 1 && out[0].method == "copyMessage" && out[0].json.contains(R"("chat_id":9)") &&
             out[0].json.contains(R"("from_chat_id":5)") && out[0].json.contains(std::format(R"("message_id":{})", quoted)),
         "copy_to -> copyMessage");
  out = run([](context& c) -> task<> {
    auto sent = co_await c.reply(tg::send_photo{.photo = tg::input_file::from_id("AgAD")});
    expect(sent->chat.id == 5, "reply(params) returns sent_message");
  });
  expect(out.size() == 1 && out[0].method == "sendPhoto" && out[0].json.contains(R"("chat_id":5)"), "reply(params)");

  // default parse mode
  bot.configure([](services& s) { s.api.default_parse_mode = "HTML"; });
  out = run([](context& c) -> task<> {
    co_await c.reply("a");
    co_await c.reply_photo(tg::input_file::from_id("AgAD"), "cap");
    co_await c.reply(tg::send_message{.text = "b", .parse_mode = "MarkdownV2"});
    co_await c.reply(tg::send_dice{});
  });
  expect(out.size() == 4 && out[0].json.contains(R"("parse_mode":"HTML")") && out[1].json.contains(R"("parse_mode":"HTML")"),
         "default parse_mode filled in");
  expect(out.size() == 4 && out[2].json.contains(R"("parse_mode":"MarkdownV2")"), "explicit parse_mode kept");
  expect(out.size() == 4 && !out[3].json.contains("parse_mode"), "methods without parse_mode untouched");
  bot.configure([](services& s) { s.api.default_parse_mode.clear(); });
  expect(html("a<b & c>") == "a&lt;b &amp; c&gt;", "Review Focus 3: html()");

  // user data
  run([](context& c) -> task<> {
    auto p = co_await c.user_data<profile>();
    expect(p.nick.empty() && p.level == 0, "user_data: absent -> T{}");
    co_await c.set_user_data(profile{"neo", 3});
    auto back = co_await c.user_data<profile>();
    expect(back.nick == "neo" && back.level == 3, "user_data roundtrip");
    co_await c.set_chat_data(profile{"room", 1});
    expect((co_await c.chat_data<profile>()).nick == "room", "chat_data roundtrip");
  });
  expect(bot.run(bot.data().user_data->get({"profile", 3})).has_value(), "user data: collection user_data, key (qualified T, user id)");

  // texts
  bot.language("ru");
  run([](context& c) -> task<> {
    expect(c.tr("cbot.cancelled") == "Отменено.", "built-in text in the user's language");
    co_return;
  });
  bot.configure([](services& s) { s.texts = nullptr; });
  run([](context& c) -> task<> {
    expect(c.tr("cbot.cancelled") == "Отменено.", "built-in texts without an i18n in services");
    expect(c.tr("no.such.key") == "no.such.key", "unknown key -> key");
    co_return;
  });
  bot.language("en");

  // callbacks: typed data codec, explicit answer is not doubled
  auto data = encode_button(vote{-1});
  expect(data.size() <= 64, "encode_button: fits callback_data");
  expect(decode_button<vote>(data).value->delta == -1, "decode_button roundtrip");
  expect(decode_button<other_cb>(data).status == button_status::invalid, "decode_button: other type rejected");
  out = bot.press("x");
  expect(out.size() == 1 && out[0].json.contains(R"("text":"ok")"), "explicit answer() not doubled");

  }

  // middleware order and short-circuit
  {
    testing::harness<^^mw_mod> t2({.threads = 1});
    auto& b2 = t2.bot();
    auto& trace = mw_mod::g_trace;
    auto& stop = mw_mod::g_stop;
    b2.text("x");
    expect(trace == std::vector<std::string>{"a>", "b>", "h", "<a"}, "middleware order");
    trace.clear();
    stop = true;
    b2.text("x");
    expect(trace == std::vector<std::string>{"a>", "b>", "<a"}, "middleware short-circuit");
  }
  return finish();
}
