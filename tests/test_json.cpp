import std;
import cbot.json;
import cbot.testing;

using cbot::json::raw_json;

struct inner {
  std::int64_t id;
  std::string name;
};
enum class mode { polling, webhook };
struct photo_m {
  static constexpr std::string_view json_type = "photo";
  std::string media;
};
struct video_m {
  static constexpr std::string_view json_type = "video";
  std::string media;
  std::optional<int> duration;
};
struct outer {
  inner in;
  std::optional<std::string> note;
  std::vector<int> xs;
  mode m;
  std::string from_;
  std::variant<photo_m, video_m> media;
  std::shared_ptr<const inner> next;
  raw_json extra;
};
struct with_id {
  std::variant<std::int64_t, std::string> chat_id;
  double ratio = 0;
  bool flag = false;
  std::vector<std::vector<std::string>> grid;
};

int main() {
  {
    outer o{inner{7, "seven"}, "n", {1, 2, 3}, mode::webhook, "me", video_m{"v", 3},
            std::make_shared<const inner>(inner{8, "eight"}), raw_json{R"({"k":1})"}};
    auto text = cbot::json::serialize(o);
    auto back = cbot::json::parse<outer>(text);
    expect(back.has_value(), std::format("roundtrip parses: {}", back ? "" : back.error()));
    if (back) {
      expect(back->in.id == 7 && back->in.name == "seven", "roundtrip: nested");
      expect(back->note == "n" && back->xs == std::vector<int>{1, 2, 3}, "roundtrip: optional + vector");
      expect(back->m == mode::webhook && back->from_ == "me", "roundtrip: enum + renamed field");
      expect(std::holds_alternative<video_m>(back->media) && std::get<video_m>(back->media).duration == 3,
             "roundtrip: variant");
      expect(back->next && back->next->id == 8, "roundtrip: shared_ptr");
      expect(back->extra.text == R"({"k":1})", std::format("roundtrip: raw_json '{}'", back->extra.text));
    }
    expect(text.contains(R"("from":"me")") && !text.contains("from_"), "renamed key in output");
    expect(text.contains(R"("type":"video")"), "variant writes type");
  }
  {
    auto r = cbot::json::parse<outer>(
        R"({"in":{"id":1,"name":"a"},"xs":[],"m":"webhook","from":"a","media":{"type":"photo","media":"x"},"extra":{"k":1},"zzz":1})");
    expect(r.has_value(), std::format("optional_absent parses: {}", r ? "" : r.error()));
    if (r) {
      expect(!r->note && !r->next, "optional_absent: nullopt / nullptr");
      expect(r->m == mode::webhook && r->from_ == "a", "optional_absent: enum + from");
      expect(r->extra.text == R"({"k":1})", "optional_absent: raw");
      expect(std::holds_alternative<photo_m>(r->media), "variant_by_type: photo");
    }
  }
  {
    outer o{};
    o.media = photo_m{"p"};
    auto text = cbot::json::serialize(o);
    expect(!text.contains("note") && !text.contains("next"), std::format("skip_nullopt: {}", text));
  }
  {
    auto r = cbot::json::parse<outer>(
        R"({"in":{"id":"str","name":"a"},"xs":[],"m":"polling","from":"a","media":{"type":"photo","media":"x"},"extra":null})");
    expect(!r && r.error().contains("in.id"), std::format("error_path: {}", r ? "parsed?!" : r.error()));
    auto bad_type = cbot::json::parse<outer>(
        R"({"in":{"id":1,"name":"a"},"xs":[],"m":"polling","from":"a","media":{"type":"gif","media":"x"},"extra":null})");
    expect(!bad_type, "unknown variant type is an error");
    auto missing = cbot::json::parse<inner>(R"({"id":1})");
    expect(!missing && missing.error().contains("name"), "missing required field");
    auto garbage = cbot::json::parse<inner>("not json");
    expect(!garbage, "invalid json");
  }
  {
    auto r = cbot::json::parse<inner>(R"({"id":1234567890123,"name":"Привет 👋"})");
    expect(r && r->id == 1234567890123, "big_ids");
    expect(r && r->name == "Привет 👋", "utf8 parse");
    expect(cbot::json::serialize(*r).contains("Привет 👋"), "utf8 serialize");
  }
  {
    auto a = cbot::json::parse<with_id>(R"({"chat_id":-100123,"ratio":0.5,"flag":true,"grid":[["a","b"],["c"]]})");
    expect(a && std::get<std::int64_t>(a->chat_id) == -100123 && a->ratio == 0.5 && a->flag, "int/string variant: int");
    expect(a && a->grid.size() == 2 && a->grid[0][1] == "b", "nested vectors");
    auto b = cbot::json::parse<with_id>(R"({"chat_id":"@channel","grid":[]})");
    expect(b && std::get<std::string>(b->chat_id) == "@channel", "int/string variant: string");
    expect(cbot::json::serialize(with_id{"@c"}).contains(R"("chat_id":"@c")"), "variant serialize by value");
  }
  expect(cbot::json::extract(R"({"ok":true,"result":{"id":5}})", "result") == R"({"id":5})", "extract");
  return finish();
}
