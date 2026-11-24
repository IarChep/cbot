import std;
import cbot.json;
import cbot.tg.types;
import cbot.bot.update_info;
import cbot.testing;

using namespace cbot;

// Optional Bot API objects are boxed: an update with every kind held by value was 280 608 bytes and
// was moved ~6 times per update on its way to a handler.
static_assert(sizeof(tg::update) <= 512 && sizeof(tg::message) <= 4096, "Bot API objects held by value again");

update_info of(std::string_view json, tg::update& keep) {
  auto u = json::parse<tg::update>(json);
  expect(u.has_value(), u ? "" : u.error());
  keep = std::move(*u);
  return inspect(keep);
}

int main() {
  tg::update u;
  auto i = of(R"({"update_id":1,"message":{"message_id":2,"date":1,"chat":{"id":5,"type":"private"},
                 "from":{"id":7,"is_bot":false,"first_name":"A"},"text":"hi"}})", u);
  expect(i.kind == "message" && i.chat && i.chat->id == 5 && i.from && i.from->id == 7 && i.message, "message");
  expect(ordering_key(i) == 5, "message: key = chat");

  i = of(R"({"update_id":1,"callback_query":{"id":"q","from":{"id":8,"is_bot":false,"first_name":"B"},"chat_instance":"c",
           "data":"x","message":{"message_id":3,"date":1,"chat":{"id":6,"type":"group","title":"g"},
           "from":{"id":99,"is_bot":true,"first_name":"bot"}}}})", u);
  expect(i.kind == "callback_query" && i.message && i.message->message_id == 3, "callback: message under the button");
  expect(i.from && i.from->id == 8, "callback: from = who pressed, not the message author");
  expect(i.chat && i.chat->id == 6, "callback: chat of the message");

  i = of(R"({"update_id":1,"callback_query":{"id":"q","from":{"id":8,"is_bot":false,"first_name":"B"},
           "chat_instance":"c","inline_message_id":"im","data":"x"}})", u);
  expect(!i.chat && !i.message && ordering_key(i) == 8, "inline callback: no chat, key = user");

  i = of(R"({"update_id":1,"inline_query":{"id":"q","from":{"id":9,"is_bot":false,"first_name":"C"},"query":"","offset":""}})", u);
  expect(i.kind == "inline_query" && i.from && i.from->id == 9 && !i.chat, "inline_query");

  i = of(R"({"update_id":1,"my_chat_member":{"chat":{"id":-10,"type":"group","title":"g"},
           "from":{"id":11,"is_bot":false,"first_name":"D"},"date":1,
           "old_chat_member":{"status":"left","user":{"id":1,"is_bot":true,"first_name":"me"}},
           "new_chat_member":{"status":"member","user":{"id":1,"is_bot":true,"first_name":"me"}}}})", u);
  expect(i.kind == "my_chat_member" && i.chat && i.chat->id == -10 && i.from && i.from->id == 11, "my_chat_member");

  i = of(R"({"update_id":1})", u);
  expect(i.kind.empty() && !ordering_key(i), "empty update");
  return finish();
}
