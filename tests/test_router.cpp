import std;
import cbot.error;
import cbot.net;
import cbot.tg.api;
import cbot.bot.context;
import cbot.bot.router;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot;

tg::update text_update(std::string text) {
  tg::update u;
  u.update_id = 1;
  tg::message m;
  m.message_id = 1;
  m.chat.id = 5;
  m.text = std::move(text);
  u.message = std::move(m);
  return u;
}

tg::update photo_update() {
  auto u = text_update("");
  u.message->text.reset();
  u.message->photo = std::vector<tg::photo_size>{{"f", "u", 1, 1, std::nullopt}};
  return u;
}

tg::update video_update() {
  auto u = text_update("");
  u.message->text.reset();
  u.message->video = tg::video{"v", "u"};
  return u;
}

int main() {
  net::event_loop loop;
  testing::fake_transport ft;
  tg::api api("T", ft.make());

  std::vector<std::string> log;
  cbot::router r;
  r.set_bot_username("mybot");
  r.command("ping", [&](cbot::context& c) -> net::task<void> {
     log.push_back(std::format("ping[{}]", c.args()));
     co_return;
   })
      .command("boom", [&](cbot::context&) -> net::task<void> {
        throw std::runtime_error("handler failed");
        co_return;
      })
      .on<cbot::media_kind::photo>([&](cbot::context&) -> net::task<void> {
        log.push_back("photo");
        co_return;
      })
      .on_media([&](cbot::context&) -> net::task<void> {
        log.push_back("media");
        co_return;
      })
      .on_callback([&](cbot::context& c) -> net::task<void> {
        log.push_back("cb:" + *c.callback()->data);
        co_return;
      })
      .on_text([&](cbot::context& c) -> net::task<void> {
        log.push_back("text:" + *c.msg()->text);
        co_return;
      });
  // r.command("Bad Name", ...);  // must not compile: invalid command name (checked manually)

  auto run = [&](tg::update u) {
    log.clear();
    cbot::context ctx(api, std::move(u), "{}");
    loop.run(r.dispatch(ctx));
    return log.empty() ? std::string() : log[0];
  };

  expect(run(text_update("/ping")) == "ping[]", "command_match: plain");
  expect(run(text_update("/ping@mybot")) == "ping[]", "command_match: own mention");
  expect(run(text_update("/ping@MyBot  arg x")) == "ping[arg x]", "command_match: args, mention case-insensitive");
  expect(run(text_update("/ping@otherbot")) == "text:/ping@otherbot", "router_utf8_and_bot_mention: other bot");
  expect(run(text_update("/pingx")) == "text:/pingx", "router_utf8_and_bot_mention: prefix is not a match");
  expect(run(text_update("Привет 👋")) == "text:Привет 👋", "router_utf8_and_bot_mention: utf8 intact");
  expect(run(photo_update()) == "photo", "first_match_wins: photo rule");
  expect(run(video_update()) == "media", "first_match_wins: media fallback");

  {
    tg::update u;
    u.callback_query = tg::callback_query{"q", tg::user{1, false, "A"}, std::nullopt, std::nullopt, "ci", "data1"};
    expect(run(std::move(u)) == "cb:data1", "callback_routed");
  }

  expect(run(text_update("/boom")).empty(), "handler_throws: dispatch does not throw");
  expect(run(text_update("/ping")) == "ping[]", "handler_throws: next dispatch fine");

  {
    cbot::context ctx(api, text_update("x"), "{}");
    expect_throws<cbot::error>([&] { ctx.kv(); }, "kv_missing_throws");
    expect(cbot::kind_of(*photo_update().message) == cbot::media_kind::photo, "kind_of photo");
    expect(!cbot::kind_of(*text_update("t").message), "kind_of text = none");
  }
  {
    ft.replies.emplace_back(R"({"ok":true,"result":{"message_id":2,"date":1,"chat":{"id":5,"type":"private"}}})");
    cbot::context ctx(api, text_update("x"), "{}");
    auto sent = loop.run(ctx.reply("hello"));
    expect(ft.requests.back().body.contains(R"("chat_id":5)") && ft.requests.back().body.contains(R"("text":"hello")"),
           "reply goes to the same chat");
    expect(sent.msg()->message_id == 2, "reply returns sent_message");
  }
  return finish();
}
