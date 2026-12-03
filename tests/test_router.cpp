import std;
import cbot.error;
import cbot.core;
import cbot.tg.api;
import cbot.storage;
import cbot.storage.database;
import cbot.bot.router;
import cbot.testing.bot;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;
using cbot::task;

namespace a {
enum class step { one, two };
}
namespace b {
enum class step { one, two };
}
enum class s { a, b };

struct press {
  int n = 0;
};
struct cnt {
  [[=cbot::range(-1, 1)]] int delta = 0;
};
struct [[=cbot::button_id(501)]] old_cnt {  // an older schema of the same button
  bool up;
};
struct [[=cbot::button_id(501)]] new_cnt {
  bool up;
  [[=cbot::range(0, 9)]] int step;
};
struct [[=cbot::button_id(501)]] clash {  // another type, the same id
  int z;
};
struct note {  // up to 200 bytes: a long one does not fit in callback_data
  [[=cbot::max_len(200)]] std::string text;
};
struct [[=cbot::inline_only{}]] short_note {
  [[=cbot::max_len(200)]] std::string text;
};
struct user_role {
  std::string name;
};
struct form {
  std::string name;
  int age = 0;
};

// Counts the calls of the FSM collection under test (a collection over an implementation of its own).
using fsm_key = std::pair<std::int64_t, std::int64_t>;
struct counting_fsm final : storage::collection_impl_iface<fsm_key, cbot::detail::fsm_record> {
  storage::collection<fsm_key, cbot::detail::fsm_record>& inner;
  std::atomic<int> gets = 0, puts = 0;
  explicit counting_fsm(storage::collection<fsm_key, cbot::detail::fsm_record>& c) : inner(c) {}
  task<std::optional<cbot::detail::fsm_record>> get(const fsm_key& k) override {
    ++gets;
    co_return co_await inner.get(k);
  }
  task<std::uint64_t> put(const fsm_key& k, const cbot::detail::fsm_record& v) override {
    ++puts;
    co_return co_await inner.put(k, v);
  }
  task<bool> create(const fsm_key& k, const cbot::detail::fsm_record& v) override { co_return co_await inner.create(k, v); }
  task<bool> replace(const fsm_key& k, const cbot::detail::fsm_record& v, std::uint64_t e) override {
    co_return co_await inner.replace(k, v, e);
  }
  task<bool> remove(const fsm_key& k, std::optional<std::uint64_t> e) override { co_return co_await inner.remove(k, e); }
};

bool sent_text(const std::vector<testing::sent>& out, std::string_view text) {
  return std::ranges::any_of(out, [&](auto& s) { return s.json.contains(std::format(R"("text":"{}")", text)); });
}

// A handler with move-only state cannot become a cbot::handler: shards run copies of it.
using move_only_lambda = decltype([p = std::unique_ptr<int>()](context&) -> task<> { co_return; });
static_assert(!std::is_constructible_v<cbot::handler, move_only_lambda>);
static_assert(std::is_copy_constructible_v<cbot::router>);

int main() {
  // ---- clone: every copy owns its own handler state (a shard each) ----
  {
    router r;
    r.command("inc", [n = 0](context&) mutable { return std::to_string(++n); });
    router r2 = r.clone();
    {
      testing::fake_bot b1;  // one loop per thread: the two bots take turns
      b1.routes().include(std::move(r));
      expect(sent_text(b1.text("/inc"), "1") && sent_text(b1.text("/inc"), "2"), "clone: original counts 1, 2");
    }
    testing::fake_bot b2;
    b2.routes().include(std::move(r2));
    expect(sent_text(b2.text("/inc"), "1"), "clone: the copy starts from its own state");
  }
  // ---- kinds, priorities, commands ----
  {
    testing::fake_bot bot;
    std::vector<std::string> log;
    auto& r = bot.routes();
    r.set_bot_username("me");
    r.on_text([&](context& c) { log.push_back("text:" + std::string(c.text())); });
    r.command("ping", [&](context& c) { log.push_back("ping[" + std::string(c.args()) + "]"); });
    r.on_state(s::a, [&](context&) { log.push_back("state a"); });
    r.command("ban", [&](context&) { log.push_back("ban"); }, F::from(42));
    r.command("go", [&](context& c) -> task<> {
      co_await c.state().set(s::a);
    });
    r.on_edited([&](context&) { log.push_back("edited"); });
    r.on_channel_post([&](context&) { log.push_back("post"); });
    r.on_inline([&](context&) { log.push_back("inline"); });
    r.on(F::update(&tg::update::my_chat_member), [&](context& c) { log.push_back(std::string(c.kind())); });
    r.on_media(media_kind::photo, [&](context&) { log.push_back("photo"); });
    r.on_media([&](context&) { log.push_back("media"); });
    r.on_callback([&](context& c) { log.push_back("cb:" + c.callback()->data.value_or("")); });

    auto run = [&](auto&& feed) {
      log.clear();
      feed();
      return log.empty() ? std::string() : log[0];
    };
    expect(run([&] { bot.text("/ping"); }) == "ping[]", "command registered after on_text still wins");
    expect(run([&] { bot.text("/unknown"); }) == "text:/unknown", "unknown command -> on_text");
    expect(run([&] { bot.text("/ping@other_bot"); }) == "text:/ping@other_bot", "command for another bot");
    expect(run([&] { bot.text("/ping@ME arg x"); }) == "ping[arg x]", "own mention, case-insensitive, args");
    expect(run([&] { bot.text("Привет 👋"); }) == "text:Привет 👋", "utf8 intact");
    expect(run([&] { bot.text("/ban", 7, 7); }) == "text:/ban", "filtered command falls through to the rest");
    expect(run([&] { bot.text("/ban", 42, 42); }) == "ban", "filtered command matches");
    bot.text("/go");
    expect(run([&] { bot.text("hello"); }) == "state a", "state rule registered after on_text wins");
    r.command("cancel", [&](context&) { log.push_back("cancel"); });
    expect(run([&] { bot.text("/cancel"); }) == "cancel", "the cancel command wins over state rules");
    expect(run([&] { bot.text("/ping"); }) == "state a", "other commands do not (state rules first)");
    expect(run([&] { bot.text("x", 2, 2); }) == "text:x", "other chat: no state");

    auto edited = R"({"update_id":90,"edited_message":{"message_id":1,"date":0,"edit_date":1,
                    "chat":{"id":3,"type":"private"},"text":"/ping"}})";
    expect(run([&] { bot.feed_json(edited); }) == "edited", "edited /ping goes to on_edited, not the command");
    auto post = R"({"update_id":91,"channel_post":{"message_id":1,"date":0,"chat":{"id":-100,"type":"channel","title":"c"},
                  "text":"/ping"}})";
    expect(run([&] { bot.feed_json(post); }) == "post", "channel post -> on_channel_post only");
    auto inl = R"({"update_id":92,"inline_query":{"id":"q","from":{"id":9,"is_bot":false,"first_name":"C"},"query":"","offset":""}})";
    expect(run([&] { bot.feed_json(inl); }) == "inline", "inline_query -> on_inline");
    auto member = R"({"update_id":93,"my_chat_member":{"chat":{"id":-10,"type":"group","title":"g"},
                    "from":{"id":11,"is_bot":false,"first_name":"D"},"date":1,
                    "old_chat_member":{"status":"left","user":{"id":1,"is_bot":true,"first_name":"me"}},
                    "new_chat_member":{"status":"member","user":{"id":1,"is_bot":true,"first_name":"me"}}}})";
    expect(run([&] { bot.feed_json(member); }) == "my_chat_member", "on(F::update(...)) for any kind");
    auto photo = R"({"update_id":94,"message":{"message_id":1,"date":0,"chat":{"id":4,"type":"private"},"caption":"c",
                   "photo":[{"file_id":"f","file_unique_id":"u","width":1,"height":1}]}})";
    expect(run([&] { bot.feed_json(photo); }) == "photo", "on_media(kind) before on_media");
    auto video = R"({"update_id":95,"message":{"message_id":1,"date":0,"chat":{"id":4,"type":"private"},
                   "video":{"file_id":"v","file_unique_id":"u","width":1,"height":1,"duration":1}}})";
    expect(run([&] { bot.feed_json(video); }) == "media", "any media");
    expect(run([&] { bot.press("data1"); }) == "cb:data1", "callback routed");
  }

  // ---- F::text vs F::caption ----
  {
    testing::fake_bot bot;
    std::string seen;
    bot.routes().on(F::text(), [&](context&) { seen = "text"; });
    bot.routes().on(F::caption(), [&](context&) { seen = "caption"; });
    bot.feed_json(R"({"update_id":1,"message":{"message_id":1,"date":0,"chat":{"id":4,"type":"private"},"caption":"c",
                  "photo":[{"file_id":"f","file_unique_id":"u","width":1,"height":1}]}})");
    expect(seen == "caption", "F::text is false for a captioned photo, F::caption true");
  }

  // ---- typed callbacks ----
  {
    testing::fake_bot bot;
    int got = 0;
    std::string raw;
    bot.routes().on_callback<cnt>([&](context&, cnt c) { got = c.delta; });
    bot.routes().on_callback<new_cnt>([&](context&, new_cnt c) { got = 10 + c.step; });
    bot.routes().on_callback([&](context& c) { raw = c.callback()->data.value_or(""); });
    auto out = bot.press(encode_button(cnt{-1}));
    expect(got == -1, "on_callback<T> routes and decodes");
    expect(out.size() == 1 && out[0].method == "answerCallbackQuery", "unanswered callback answered automatically");
    bot.press(encode_button(new_cnt{true, 7}));
    expect(got == 17, "a second typed button");
    got = 0;
    out = bot.press(encode_button(old_cnt{true}));
    expect(got == 0 && raw == encode_button(old_cnt{true}), "with a rule for raw data, that rule takes an old button");
    out = bot.press("yes");
    expect(got == 0 && raw == "yes" && out.size() == 1, "raw callback data goes to on_callback(f)");
    raw.clear();
    out = bot.press(std::string(64, 'z'));  // any UTF-8 is some number; its type id is not a registered one
    expect(got == 0 && raw == std::string(64, 'z') && out.size() == 1, "long raw data goes to on_callback(f) untouched");
    // Any UTF-8 string is some number, and some raw strings carry a registered type's id ('Юз}Р' carries
    // cnt's). Raw data is still raw (spec D.7).
    auto twin_of = [](auto want) {  // random printable strings: a fixed family may miss some ids
      std::mt19937 gen(7);
      for (int i = 0; i < 10'000'000; ++i) {
        std::string s;  // Latin and Cyrillic, as raw data of real bots ("yes", "да")
        for (int k = 0; k < 4; ++k) {
          int cp = std::uniform_int_distribution<int>(0, 1)(gen) ? std::uniform_int_distribution<int>(0x21, 0x7e)(gen)
                                                                : std::uniform_int_distribution<int>(0x410, 0x44f)(gen);
          if (cp < 0x80) s += char(cp);
          else s += {char(0xC0 | (cp >> 6)), char(0x80 | (cp & 0x3F))};
        }
        if (auto t = peek_tag(s); t && want(*t)) return s;
      }
      return std::string("none");
    };
    for (auto twin : {twin_of([](button_tag_t t) { return t.id == button_tag<cnt>().id && t.check != button_tag<cnt>().check; })}) {
      expect(twin != "none", "a raw string with the wanted id exists");
      raw.clear();
      out = bot.press(twin);
      expect(got == 0 && raw == twin, std::format("raw data '{}' with a typed id goes to on_callback(f), got '{}'", twin, raw));
    }
    expect_throws<std::logic_error>([&] { bot.routes().on_callback<cnt>([](context&, cnt) {}); },
                                    "two on_callback<T> for one type");
    expect_throws<std::logic_error>([&] { bot.routes().on_callback<clash>([](context&, clash) {}); },
                                    "two types with one button id");
    router r2;
    r2.on_state(a::step::one, [](context&) {});
    r2.on_state(b::step::one, [](context&) {});  // qualified keys: no clash
    expect(true, "same enum name in two namespaces");
  }

  // ---- an old button with no rule for raw data: out of date ----
  {
    testing::fake_bot bot;
    int got = 0;
    bot.routes().on_callback<new_cnt>([&](context&, new_cnt c) { got = 10 + c.step; });
    auto out = bot.press(encode_button(old_cnt{true}));
    expect(got == 0 && out.size() == 1 && out[0].method == "answerCallbackQuery" && out[0].json.contains("out of date"),
           "a button of an older schema: answered as out of date, not decoded");
  }

  // ---- button data stored on the server (spec D.5) ----
  {
    testing::fake_bot bot;
    std::string got;
    bot.routes().command("notes", [](context& c) -> task<> {
      co_await c.reply("notes", tg::keyboard{}.button("short", note{"hi"}).button("long", note{std::string(200, 'x')}));
    });
    bot.routes().on_callback<note>([&](context&, note n) { got = n.text; });
    auto out = bot.text("/notes");
    auto data = out.empty() ? std::vector<std::string>{} : testing::callback_data(out.back());
    expect(data.size() == 2 && data[0].size() <= 64 && data[1].size() <= 64,
           std::format("both buttons fit in callback_data: {} sent, last {}", out.size(), out.empty() ? "" : out.back().json.substr(0, 300)));
    if (data.size() == 2) {
      bot.press(data[0]);
      expect(got == "hi", "a short value travels in the button");
      bot.press(data[1]);
      expect(got == std::string(200, 'x'), "a long value comes back from the store");
      got.clear();
      auto key = stored_button_key(data[1]);
      expect(key.has_value(), "the long button refers to a stored record");
      if (key) bot.run(bot.data().buttons->remove(*key));  // the record expired
      out = bot.press(data[1]);
      expect(got.empty() && out.size() == 1 && out[0].json.contains("out of date"), "an expired record: out of date");
    }
    expect_throws<std::length_error>([] { (void)encode_button(note{std::string(200, 'x')}); },
                                     "encode_button alone: the long value does not fit");
    expect_throws<std::length_error>([] { tg::keyboard{}.button("x", short_note{std::string(200, 'x')}); },
                                     "inline_only: a long value is an error, not stored");
    expect(tg::keyboard{}.button("x", short_note{"ok"}).stores().empty(), "inline_only: a short value is fine");
  }

  // ---- errors through middleware, next() twice, context data, sub-routers ----
  {
    testing::fake_bot bot;
    auto& r = bot.routes();
    bool seen = false;
    int errors = 0;
    std::string role;
    r.use([&](context& c, next n) -> task<> {
      c.set(user_role{"admin"});
      try {
        co_await n();
      } catch (...) {
        seen = true;
        throw;
      }
    });
    r.on_error([&](context&, std::exception_ptr) -> task<> {
      ++errors;
      co_return;
    });
    r.command("boom", [](context&) -> task<> {
      throw std::runtime_error("handler failed");
      co_return;
    });
    r.command("role", [&](context& c) { role = c.get<user_role>().name; });
    r.command("nothing", [&](context& c) { (void)c.get<form>(); });

    router admin;
    std::vector<std::string> trace;
    admin.filter(F::from(42));
    admin.use([&](context&, next n) -> task<> {
      trace.push_back("admin mw");
      co_await n();
    });
    admin.command("secret", [&](context&) { trace.push_back("secret"); });
    r.include(std::move(admin));
    r.on_text([&](context&) { trace.push_back("root text"); });

    bot.text("/boom");
    expect(seen && errors == 1, "handler exception passes through middleware, on_error once");
    bot.text("/role");
    expect(role == "admin", "c.set in middleware -> c.get in handler");
    errors = 0;
    bot.text("/nothing");
    expect(errors == 1, "c.get without set -> cbot::error -> on_error");
    bot.text("/secret", 7, 7);
    expect(trace == std::vector<std::string>{"root text"}, "sub-router filter: other user falls through");
    trace.clear();
    bot.text("/secret", 42, 42);
    expect(trace == std::vector<std::string>{"admin mw", "secret"}, "sub-router rule with its middleware");
    trace.clear();
    bot.text("hi", 42, 42);
    expect(trace == std::vector<std::string>{"root text"}, "sub-router middleware not run for root rules");
  }
  {
    testing::fake_bot bot;
    int errors = 0;
    std::string what;
    bot.routes().use([](context&, next n) -> task<> {
      co_await n();
      co_await n();
    });
    bot.routes().on_error([&](context&, std::exception_ptr e) -> task<> {
      ++errors;
      what = describe(e);
      co_return;
    });
    bot.routes().on_text([](context&) {});
    bot.text("x");
    expect(errors == 1 && what.contains("twice"), "next() twice -> logic_error -> on_error: " + what);
  }

  // ---- FSM: one read and one write per step, TTL, clear ----
  {
    testing::fake_bot bot({.threads = 1});  // the counting wrapper is shard 0's collection
    auto& real = *bot.data().fsm;
    auto owned = std::make_unique<counting_fsm>(real);
    auto* kv = owned.get();
    storage::collection<fsm_key, cbot::detail::fsm_record> counted("fsm", std::move(owned));
    bot.configure([&](services& s) { s.data->fsm = &counted; });
    auto& r = bot.routes();
    r.command("start", [](context& c) -> task<> { co_await c.state().set(s::a, form{"Ann"}); });
    r.on_state(s::a, [](context& c) -> task<> {
      auto f = co_await c.state().data<form>();
      f.age = 30;
      co_await c.state().set(s::b, f);
    });
    std::string name;
    r.on_state(s::b, [&](context& c) -> task<> {
      name = (co_await c.state().data<form>()).name;
      co_await c.state().clear();
    });
    bot.text("/start");
    kv->gets = kv->puts = 0;
    bot.text("30");
    expect(kv->gets == 1 && kv->puts == 1, std::format("dialog step: 1 get + 1 put (got {} + {})", kv->gets.load(), kv->puts.load()));
    bot.text("again");
    expect(name == "Ann", "data kept across steps");
    expect(!bot.run(real.get({1, 1})), "clear removes the record");
  }
  {  // the FSM's TTL: dialog_timeout when storage opens
    testing::fake_bot bot({.dialog_timeout = 1s});
    auto& r = bot.routes();
    r.command("start", [](context& c) -> task<> { co_await c.state().set(s::a, form{"Ann"}); });
    bool stepped = false;
    r.on_state(s::a, [&](context&) { stepped = true; });
    bot.text("/start");
    bot.run(cbot::sleep(1100ms));
    bot.text("again");
    expect(!stepped, "state expires after dialog_timeout");
    bot.text("/start");
    bot.text("again");
    expect(stepped, "state kept within dialog_timeout");
  }
  return finish();
}
