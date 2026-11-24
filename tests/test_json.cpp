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
// discriminator under another key (ChatMember style)
struct owner_m {
  static constexpr std::string_view json_type = "creator";
  static constexpr std::string_view json_tag = "status";
  std::int64_t id = 0;
};
struct left_m {
  static constexpr std::string_view json_type = "left";
  static constexpr std::string_view json_tag = "status";
  std::int64_t id = 0;
};
// self-recursive union (RichText style): a class derived from its variant
struct rich;
struct bold_m {
  static constexpr std::string_view json_type = "bold";
  std::shared_ptr<const rich> text;
};
struct rich : std::variant<std::string, std::vector<rich>, bold_m> {
  using variant::variant;
};
enum class color { red, green, blue };
namespace a {
enum class step { one, two };
}
namespace b {
enum class step { one, two };
}
struct base {
  std::string token;
};
struct derived : base {
  int y = 0;
};
struct with_id {
  std::variant<std::int64_t, std::string> chat_id;
  double ratio = 0;
  bool flag = false;
  std::vector<std::vector<std::string>> grid;
};

struct with_map {
  std::map<std::string, int> counts;
  std::variant<std::string, std::map<std::string, std::string>> storage = std::string("memory");
};

int main() {
  {  // std::map<std::string, V> is a JSON object; a variant of a string and a map takes either
    auto m = cbot::json::parse<with_map>(R"({"counts":{"a":1,"b":2},"storage":{"default":"memory","cache":"redis://h"}})");
    expect(m && m->counts.size() == 2 && m->counts.at("b") == 2, std::format("map: parsed {}", m ? "" : m.error()));
    expect(m && std::get<1>(m->storage).at("cache") == "redis://h", "variant: the object alternative");
    expect(m && cbot::json::serialize(*m) == R"({"counts":{"a":1,"b":2},"storage":{"cache":"redis://h","default":"memory"}})",
           std::format("map: written back {}", m ? cbot::json::serialize(*m) : ""));
    auto s = cbot::json::parse<with_map>(R"({"counts":{},"storage":"sqlite:x.db"})");
    expect(s && std::get<0>(s->storage) == "sqlite:x.db", "variant: the string alternative");
    auto bad = cbot::json::parse<with_map>(R"({"counts":{"a":1,"b":"x"}})");
    expect(!bad && bad.error() == "counts.b: expected integer", std::format("map: error path '{}'", bad ? "" : bad.error()));
  }
  {
    using namespace cbot::json;
    static_assert(enum_name(color::red) == "red");
    expect(enum_name(color(7)) == "?", "enum_name: not an enumerator");
    expect(enum_from<color>("blue") == color::blue, "enum_from: known");
    expect(!enum_from<color>("x"), "enum_from: unknown");
    expect(qualified_name<a::step>() == "a::step", std::format("qualified_name: '{}'", qualified_name<a::step>()));
    expect(qualified_name<a::step>() != qualified_name<b::step>(), "qualified_name: distinct namespaces");
    expect(qualified_name<color>() == "color", "qualified_name: global");
    expect(enum_key(a::step::two) == "a::step.two", std::format("enum_key: '{}'", enum_key(a::step::two)));
    static_assert(serializable<derived> && serializable<std::optional<std::vector<color>>>);
    static_assert(!serializable<std::mutex> && !serializable<int*>);

    auto d = parse<derived>(R"({"token":"t","y":2})");
    expect(d && d->token == "t" && d->y == 2, "base class: parse fills base and own fields");
    auto text = serialize(derived{{"t"}, 2});
    expect(text == R"({"token":"t","y":2})", std::format("base class: serialize '{}'", text));
    auto miss = parse<derived>(R"({"y":2})");
    expect(!miss && miss.error() == "token: missing", std::format("base class: missing required '{}'", miss ? "" : miss.error()));
  }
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
  {
    using member = std::variant<owner_m, left_m>;
    auto m = cbot::json::parse<member>(R"({"status":"left","id":4})");
    expect(m && std::get<left_m>(*m).id == 4, "json_tag: read by status");
    expect(cbot::json::serialize(member{owner_m{.id = 1}}) == R"({"status":"creator","id":1})", "json_tag: write");
    expect(cbot::json::serialize(owner_m{.id = 2}) == R"({"status":"creator","id":2})", "tagged struct alone writes tag");
  }
  {
    auto r = cbot::json::parse<rich>(R"(["a",{"type":"bold","text":"b"},[{"type":"bold","text":["c"]}]])");
    expect(r.has_value(), "rich: parses");
    if (r) {
      auto& items = std::get<std::vector<rich>>(*r);
      expect(items.size() == 3 && std::get<std::string>(items[0]) == "a", "rich: string alternative");
      expect(std::get<std::string>(*std::get<bold_m>(items[1]).text) == "b", "rich: tagged object alternative");
      std::visit([](auto&&) {}, *r);  // usable as a variant
    }
    expect(cbot::json::serialize(rich{bold_m{std::make_shared<const rich>("x")}}) == R"({"type":"bold","text":"x"})",
           "rich: write");
    expect(!cbot::json::parse<rich>("5"), "rich: number matches nothing");
  }
  expect(cbot::json::extract(R"({"ok":true,"result":{"id":5}})", "result") == R"({"id":5})", "extract");
  return finish();
}
