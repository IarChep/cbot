import std;
import cbot.core;
import cbot.http.message;
import cbot.tg.api;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot;

const http::part* find_part(const http::request& r, std::string_view name) {
  if (!r.multipart) return nullptr;
  for (auto& p : r.multipart->parts)
    if (p.name == name) return &p;
  return nullptr;
}
std::string text_of(const http::part* p) { return p ? std::get<std::string>(p->data) : std::string(); }

constexpr std::string_view ok_msg = R"({"ok":true,"result":{"message_id":9,"date":1,"chat":{"id":5,"type":"private"}}})";

int main() {
  cbot::event_loop loop;
  auto tmp = std::filesystem::temp_directory_path();
  auto jpg = tmp / "a.jpg";
  auto mp4 = tmp / "b.mp4";
  std::ofstream(jpg, std::ios::binary) << "JPEG";
  std::ofstream(mp4, std::ios::binary) << "MP4";

  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_msg);
    tg::api api("TOKEN123", ft.make());
    auto m = loop.run(api.send(tg::send_photo{.chat_id = 5, .photo = tg::input_file::from_id("AgAD")}));
    auto& r = ft.requests.at(0);
    expect(!r.multipart && r.body.contains(R"("photo":"AgAD")") && r.body.contains(R"("chat_id":5)"),
           std::format("photo_by_id: {}", r.body));
    expect(r.target == "/botTOKEN123/sendPhoto", "photo_by_id: method");
    expect(m.msg() && m.msg()->message_id == 9, "photo_by_id: result");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_msg);
    tg::api api("T", ft.make());
    loop.run(api.send_photo({.chat_id = 5, .photo = tg::input_file::from_path(jpg), .caption = "hi"}));
    auto& r = ft.requests.at(0);
    auto* photo = find_part(r, "photo");
    expect(photo && photo->filename == "a.jpg" && std::holds_alternative<std::filesystem::path>(photo->data),
           "photo_by_path: file part named after the field");
    expect(text_of(find_part(r, "chat_id")) == "5" && text_of(find_part(r, "caption")) == "hi",
           "photo_by_path: plain fields");
    expect(!find_part(r, "file0"), "photo_by_path: no separate attach part");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(R"({"ok":true,"result":[{"message_id":9,"date":1,"chat":{"id":5,"type":"private"}}]})");
    tg::api api("T", ft.make());
    auto msgs = loop.run(api.send_media_group(
        {.chat_id = 5,
         .media = {tg::input_media_photo{.media = tg::input_file::from_path(jpg), .caption = "one"},
                   tg::input_media_video{.media = tg::input_file::from_path(mp4)}}}));
    auto& r = ft.requests.at(0);
    auto media = text_of(find_part(r, "media"));
    expect(find_part(r, "file0") && find_part(r, "file1"), "media_group_attach: file parts");
    expect(media.contains("attach://file0") && media.contains("attach://file1") && media.contains(R"("type":"video")"),
           std::format("media_group_attach: media json {}", media));
    expect(msgs.size() == 1, "media_group: result parsed");
  }
  {
    testing::fake_transport ft;
    tg::api api("T", ft.make());
    auto one = std::vector<tg::input_media>{tg::input_media_photo{.media = tg::input_file::from_id("x")}};
    expect_throws<std::invalid_argument>([&] { loop.run(api.send_media_group({.chat_id = 5, .media = one})); },
                                         "media_group_limits: 1 item");
    auto eleven = std::vector<tg::input_media>(11, tg::input_media_photo{.media = tg::input_file::from_id("x")});
    expect_throws<std::invalid_argument>([&] { loop.run(api.send_media_group({.chat_id = 5, .media = eleven})); },
                                         "media_group_limits: 11 items");
    expect(ft.requests.empty(), "media_group_limits: nothing sent");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(R"({"ok":true,"result":{"file_id":"F","file_unique_id":"U","file_path":"photos/x.jpg"}})");
    ft.replies.emplace_back("JPEGDATA");
    tg::api api("TOKEN123", ft.make());
    auto data = loop.run(api.download("F"));
    expect(data == "JPEGDATA", "download_bytes: content");
    expect(ft.requests.size() == 2 && ft.requests[1].method == "GET" &&
               ft.requests[1].target == "/file/botTOKEN123/photos/x.jpg",
           "download_bytes: file URL");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_msg);
    tg::api api("T", ft.make());
    loop.run(api.send_document({.chat_id = 5, .document = tg::input_file::from_bytes("abc", "notes.txt")}));
    auto* doc = find_part(ft.requests.at(0), "document");
    expect(doc && doc->filename == "notes.txt" && text_of(doc) == "abc", "bytes upload");
  }
  std::filesystem::remove(jpg);
  std::filesystem::remove(mp4);
  return finish();
}
