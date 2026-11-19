import std;
import cbot.error;
import cbot.core;
import cbot.json;
import cbot.http.message;
import cbot.tg.api;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot;

constexpr std::string_view ok_msg = R"({"ok":true,"result":{"message_id":7,"date":1,"chat":{"id":5,"type":"private"},"text":"x"}})";

tg::message msg_5_7() {
  tg::message m;
  m.message_id = 7;
  m.chat.id = 5;
  return m;
}

int main() {
  cbot::event_loop loop;
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_msg);
    tg::api api("T", ft.make());
    tg::sent_message sm(api, msg_5_7());
    loop.run(sm.edit_text("x"));
    auto& r = ft.requests.at(0);
    expect(r.target == "/botT/editMessageText", "edit_text_chat: method");
    expect(r.body.contains(R"("chat_id":5)") && r.body.contains(R"("message_id":7)") && r.body.contains(R"("text":"x")"),
           std::format("edit_text_chat: body {}", r.body));
    expect(sm.msg() && sm.msg()->text == "x", "edit_text_chat: message refreshed");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(R"({"ok":true,"result":true})");
    tg::api api("T", ft.make());
    tg::sent_message sm(api, std::string("inl1"));
    loop.run(sm.edit_text("x"));
    auto& r = ft.requests.at(0);
    expect(r.body.contains(R"("inline_message_id":"inl1")") && !r.body.contains("chat_id"),
           std::format("edit_text_inline: {}", r.body));
  }
  {
    auto tmp = std::filesystem::temp_directory_path() / "cbot_edit.jpg";
    std::ofstream(tmp, std::ios::binary) << "JPEG";
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_msg);
    tg::api api("T", ft.make());
    tg::sent_message sm(api, msg_5_7());
    loop.run(sm.edit_media(tg::input_media_photo{.media = tg::input_file::from_path(tmp)}));
    auto& r = ft.requests.at(0);
    bool attach = false;
    if (r.multipart)
      for (auto& p : r.multipart->parts)
        if (p.name == "media") attach = std::get<std::string>(p.data).contains("attach://file0");
    expect(r.target == "/botT/editMessageMedia" && attach, "edit_media_upload");
    std::filesystem::remove(tmp);
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(R"({"ok":true,"result":true})");
    tg::api api("T", ft.make());
    tg::sent_message sm(api, msg_5_7());
    loop.run(sm.remove());
    expect(ft.requests.at(0).target == "/botT/deleteMessage", "remove_calls_delete");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(
        R"({"ok":false,"error_code":400,"description":"Bad Request: message is not modified: specified new message content and reply markup are exactly the same"})");
    tg::api api("T", ft.make());
    tg::sent_message sm(api, msg_5_7());
    bool threw = false;
    try {
      loop.run(sm.edit_text("same"));
    } catch (...) {
      threw = true;
    }
    expect(!threw, "edit_ignores_not_modified");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(R"({"ok":false,"error_code":400,"description":"Bad Request: message to edit not found"})");
    tg::api api("T", ft.make());
    tg::sent_message sm(api, msg_5_7());
    expect_throws<api_error>([&] { loop.run(sm.edit_text("y")); }, "other 400s still throw");
  }
  {
    auto kb = tg::keyboard{}.row().button("A", "a").url("Site", "https://x").build();
    expect(json::serialize(kb) ==
               R"({"inline_keyboard":[[{"text":"A","callback_data":"a"},{"text":"Site","url":"https://x"}]]})",
           std::format("keyboard_json: {}", json::serialize(kb)));
    tg::keyboard k;
    k.button("1", "one").row().button("2", "two");
    expect(k.build().inline_keyboard.size() == 2, "keyboard lvalue chaining");
    expect_throws<std::invalid_argument>([] { tg::keyboard{}.button("x", std::string(65, 'a')); },
                                         "callback_data_limit");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_msg);
    ft.replies.emplace_back(R"({"ok":true,"result":true})");
    tg::api api("T", ft.make());
    auto sm = loop.run(api.send(tg::send_message{.chat_id = 5, .text = "hi"}));
    expect(sm.msg() && sm.msg()->message_id == 7, "send() returns sent_message");
    expect(sm->message_id == 7 && (*sm).chat.id == 5, "sent_message: operator-> and operator*");
    auto copy = sm;
    expect(copy.msg() == sm.msg(), "sent_message: copies share the message");
    tg::sent_message inl(api, std::string("inline-1"));
    expect(inl.msg() == nullptr, "sent_message: inline has no message");
    expect_throws<std::logic_error>([&] { (void)*inl; }, "sent_message: *inline throws");
    loop.run(api.answer_callback_query({.callback_query_id = "q1", .text = "done"}));
    expect(ft.requests.at(1).target == "/botT/answerCallbackQuery" &&
               ft.requests.at(1).body.contains(R"("callback_query_id":"q1")"),
           "answer_callback_query");
  }
  return finish();
}
