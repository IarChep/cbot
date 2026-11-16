// High-level bot API: context shortcuts, typed callbacks, middleware, FSM, prelude.
import std;
import cbot.prelude;
import cbot.json;
import cbot.storage.memory;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot::prelude;

enum class signup { name, age };
struct signup_data {
  std::string name;
  int age = 0;
};
struct vote {
  int delta = 0;
};
struct other_cb {
  int x = 0;
};

constexpr std::string_view ok_msg = R"({"ok":true,"result":{"message_id":9,"date":1,"chat":{"id":5,"type":"private"}}})";
constexpr std::string_view ok_true = R"({"ok":true,"result":true})";

tg::update text_from(std::int64_t user, std::string text) {
  tg::update u;
  tg::message m;
  m.message_id = 1;
  m.chat.id = 5;
  m.from = tg::user{user, false, "U"};
  m.text = std::move(text);
  u.message = std::move(m);
  return u;
}

tg::update button(std::string data) {
  tg::update u;
  tg::message m;
  m.message_id = 7;
  m.chat.id = 5;
  m.text = "Счёт: 0";
  u.callback_query = tg::callback_query{"q1", tg::user{3, false, "U"}, std::move(m), std::nullopt, "ci", std::move(data)};
  return u;
}

int main() {
  cbot::net::event_loop loop;
  cbot::testing::fake_transport ft;
  tg::api api("T", ft.make());
  auto kv = cbot::storage::make_memory_kv();

  auto dispatch = [&](router& r, tg::update u) {
    context ctx(api, std::move(u), "{}", kv.get());
    loop.run(r.dispatch(ctx));
  };

  // ---- context shortcuts ----
  {
    context ctx(api, text_from(3, "hello"), "{}");
    expect(ctx.text() == "hello" && ctx.user() && ctx.user()->id == 3 && ctx.chat_id() == 5, "text/user/chat_id");
    ft.replies.emplace_back(ok_msg);
    auto sent = loop.run(ctx.reply(tg::send_photo_params{.photo = input_file::id("AgAD"), .caption = "c"}));
    auto& r = ft.requests.back();
    expect(r.target == "/botT/sendPhoto" && r.body.contains(R"("chat_id":5)") && r.body.contains(R"("photo":"AgAD")"),
           std::format("reply(params) fills chat_id: {}", r.body));
    expect(sent.msg()->message_id == 9, "reply(params) returns sent_message");
    context none(api, tg::update{}, "{}");
    expect(none.text().empty() && !none.user() && !none.chat_id(), "shortcuts on an empty update");
  }

  // ---- typed callbacks ----
  {
    auto data = tg::encode_callback(vote{-1});
    expect(data == R"(vote:{"delta":-1})", std::format("encode_callback: {}", data));
    expect(tg::decode_callback<vote>(data)->delta == -1, "decode_callback roundtrip");
    expect(!tg::decode_callback<other_cb>(data), "decode_callback: other type rejected");
    auto kb = tg::keyboard{}.button("−1", vote{-1}).build();
    expect(kb.inline_keyboard[0][0].callback_data == data, "keyboard button with typed data");

    router r;
    int got = 0;
    r.on_callback<vote>([&](context& c, vote v) -> task<> {
      got = v.delta;
      co_await c.edit("Счёт: -1");
    });
    ft.requests.clear();
    ft.replies.emplace_back(ok_msg);
    ft.replies.emplace_back(ok_true);
    dispatch(r, button(data));
    expect(got == -1, "on_callback<T> routes and decodes");
    expect(ft.requests.size() == 2 && ft.requests[0].target == "/botT/editMessageText" &&
               ft.requests[0].body.contains(R"("message_id":7)"),
           "edit() edits the message under the button");
    expect(ft.requests[1].target == "/botT/answerCallbackQuery", "unanswered callback is answered automatically");

    got = 0;
    ft.requests.clear();
    ft.replies.emplace_back(ok_true);
    dispatch(r, button(tg::encode_callback(other_cb{1})));
    expect(got == 0, "on_callback<T> ignores other types");
    expect(ft.requests.size() == 1 && ft.requests[0].target == "/botT/answerCallbackQuery",
           "even unhandled callbacks get answered (no spinner)");

    router r2;
    r2.on_callback<vote>([&](context& c, vote) -> task<> { co_await c.answer("ok"); });
    ft.requests.clear();
    ft.replies.emplace_back(ok_true);
    dispatch(r2, button(data));
    expect(ft.requests.size() == 1 && ft.requests[0].body.contains(R"("text":"ok")"), "explicit answer() not doubled");
  }

  // ---- middleware ----
  {
    router r;
    std::vector<std::string> trace;
    r.use([&](context&, next n) -> task<> {
      trace.push_back("a>");
      co_await n();
      trace.push_back("<a");
    });
    r.use([&](context& c, next n) -> task<> {
      trace.push_back("b>");
      if (c.text() == "blocked") co_return;  // short-circuit: handler never runs
      co_await n();
      trace.push_back("<b");
    });
    r.on_text([&](context&) -> task<> {
      trace.push_back("h");
      co_return;
    });
    dispatch(r, text_from(1, "hi"));
    expect(trace == std::vector<std::string>{"a>", "b>", "h", "<b", "<a"}, "middleware order");
    trace.clear();
    dispatch(r, text_from(1, "blocked"));
    expect(trace == std::vector<std::string>{"a>", "b>", "<a"}, "middleware short-circuit");

    router r3;
    r3.use([](context&, next) -> task<> {
      throw std::runtime_error("mw failed");
      co_return;
    });
    bool threw = false;
    try {
      dispatch(r3, text_from(1, "x"));
    } catch (...) {
      threw = true;
    }
    expect(!threw, "middleware exception is logged, not thrown");
  }

  // ---- FSM ----
  {
    router r;
    std::vector<std::string> said;
    r.command("signup", [&](context& c) -> task<> {
      co_await c.state().set(signup::name);
      said.push_back("ask name");
    });
    r.command("cancel", [&](context& c) -> task<> {
      co_await c.state().clear();
      said.push_back("cancelled");
    });
    r.on_state(signup::name, [&](context& c) -> task<> {
      co_await c.state().update<signup_data>([&](signup_data& d) { d.name = std::string(c.text()); });
      co_await c.state().set(signup::age);
      said.push_back("ask age");
    });
    r.on_state(signup::age, [&](context& c) -> task<> {
      auto d = co_await c.state().update<signup_data>([&](signup_data& d) { d.age = std::stoi(std::string(c.text())); });
      co_await c.state().clear();
      said.push_back(std::format("done {} {}", d.name, d.age));
    });
    r.on_text([&](context&) -> task<> {
      said.push_back("echo");
      co_return;
    });

    dispatch(r, text_from(1, "/signup"));
    dispatch(r, text_from(2, "Bob"));  // another user: not in the scenario
    dispatch(r, text_from(1, "Ann"));
    dispatch(r, text_from(1, "30"));
    dispatch(r, text_from(1, "after"));
    expect(said == std::vector<std::string>{"ask name", "echo", "ask age", "done Ann 30", "echo"},
           std::format("fsm scenario: {}", said));

    said.clear();
    dispatch(r, text_from(1, "/signup"));
    dispatch(r, text_from(1, "/cancel"));
    dispatch(r, text_from(1, "Ann"));
    expect(said == std::vector<std::string>{"ask name", "cancelled", "echo"}, "fsm cancel");

    context ctx(api, text_from(1, "x"), "{}", kv.get());
    expect(loop.run(ctx.state().current()).empty(), "fsm cleared state is empty");
    loop.run(ctx.state().set(signup::age));
    expect(loop.run(ctx.state().current()) == "signup.age", "state key is <enum>.<value>");
    expect(loop.run(ctx.state().is(signup::age)), "fsm is()");

    loop.run(ctx.state().set(signup::name, std::chrono::seconds(1)));
    loop.run(sleep(std::chrono::milliseconds(1100)));
    context later(api, text_from(1, "x"), "{}", kv.get());
    expect(loop.run(later.state().current()).empty(), "fsm state expires after its ttl");
  }
  return finish();
}
