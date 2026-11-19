import std;
import cbot.error;
import cbot.core;
import cbot.tg.types;
import cbot.tg.api;
import cbot.json;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot;
using namespace std::chrono_literals;

int main() {
  cbot::event_loop loop;
  {
    testing::fake_transport ft;
    ft.replies.push_back(R"({"ok":true,"result":{"id":1,"is_bot":true,"first_name":"cbot","username":"cbot_bot"}})");
    tg::api api("TOKEN123", ft.make());
    auto me = loop.run(api.get_me());
    expect(me.username == "cbot_bot" && me.is_bot, "get_me_parses");
    expect(ft.requests.size() == 1 && ft.requests[0].target == "/botTOKEN123/getMe", "get_me target");
    expect(ft.requests[0].method == "POST" && ft.requests[0].hdrs["content-type"] == "application/json",
           "json content type");
  }
  {
    testing::fake_transport ft;
    ft.replies.push_back(R"({"ok":false,"error_code":400,"description":"Bad Request: chat not found"})");
    tg::api api("TOKEN123", ft.make());
    try {
      loop.run(api.get_me());
      expect(false, "api_error_thrown: no exception");
    } catch (const api_error& e) {
      std::string_view what = e.what();
      expect(e.code == 400 && what.contains("chat not found"), "api_error_thrown: code + description");
      expect(!what.contains("TOKEN123"), "api_error_thrown: token not leaked");
      expect(what.contains("getMe"), "api_error_thrown: names the method");
    }
  }
  {
    testing::fake_transport ft;
    ft.replies.push_back(R"({"ok":false,"error_code":429,"description":"Too Many Requests","parameters":{"retry_after":1}})");
    ft.replies.push_back(R"({"ok":true,"result":{"id":2,"is_bot":true,"first_name":"x"}})");
    tg::api api("T", ft.make());
    auto t0 = cbot::clock::now();
    auto me = loop.run(api.get_me());
    expect(me.id == 2 && ft.requests.size() == 2, "retry_after_429: retried");
    expect(cbot::clock::now() - t0 >= 1s, "retry_after_429: waited");
  }
  {
    auto u = json::parse<tg::update>(R"({"update_id":10,"message":{"message_id":5,"date":1,
      "from":{"id":3,"is_bot":false,"first_name":"Ann"},
      "chat":{"id":3,"type":"private","first_name":"Ann"},
      "caption":"look",
      "photo":[{"file_id":"a","file_unique_id":"ua","width":90,"height":90},
               {"file_id":"b","file_unique_id":"ub","width":320,"height":320,"file_size":100},
               {"file_id":"c","file_unique_id":"uc","width":800,"height":800}],
      "reply_to_message":{"message_id":4,"date":0,"chat":{"id":3,"type":"private"},"text":"hi"}}})");
    expect(u.has_value(), std::format("parse_update: {}", u ? "" : u.error()));
    if (u) {
      auto& m = *u->message;
      expect(m.photo && m.photo->size() == 3 && m.caption == "look", "parse_update: photo + caption");
      expect(m.from && m.from->first_name == "Ann" && m.chat.id == 3, "parse_update: from + chat");
      expect(m.reply_to_message && m.reply_to_message->text == "hi", "parse_update: reply_to_message");
    }
  }
  {
    // generated API: call by params struct, result type from the struct, tagged unions both ways
    testing::fake_transport ft;
    ft.replies.push_back(R"({"ok":true,"result":{"status":"administrator","user":{"id":7,"is_bot":false,"first_name":"A"},
      "can_be_edited":false,"is_anonymous":false,"can_manage_chat":true}})");
    ft.replies.push_back(R"({"ok":true,"result":true})");
    ft.replies.push_back(R"({"ok":true,"result":{"message_id":9,"date":1,"chat":{"id":5,"type":"private"},
      "dice":{"emoji":"🎲","value":4}}})");
    tg::api api("T", ft.make());
    tg::chat_member member = loop.run(api(tg::get_chat_member{.chat_id = -100, .user_id = 7}));
    auto* admin = std::get_if<tg::chat_member_administrator>(&member);
    expect(admin && admin->user.id == 7 && admin->can_manage_chat, "typed call: union read by status");
    expect(ft.requests[0].target == "/botT/getChatMember" && ft.requests[0].body.contains(R"("chat_id":-100)"),
           "typed call: method + params");
    bool ok = loop.run(api.set_my_commands(
        {.commands = {{.command = "a", .description = "b"}}, .scope = tg::bot_command_scope_all_private_chats{}}));
    expect(ok && ft.requests[1].body.contains(R"("scope":{"type":"all_private_chats"})"),
           std::format("short call writes the union tag: {}", ft.requests[1].body));
    auto m = loop.run(api.send_dice({.chat_id = 5}));
    expect(m->dice && m->dice->value == 4, "short call returns sent_message for Message results");
  }
  return finish();
}
