// Routing of updates to module handlers (from the phase-4 router tests, plan 5a task 7): kinds,
// priorities, commands and mentions, FSM states, typed and raw buttons, button data on the server,
// errors through middleware, context data, the FSM's reads, writes and TTL.
import std;
import cbot.error;
import cbot.core;
import cbot.tg.api;
import cbot.storage;
import cbot.storage.database;
import cbot.bot.router;
import cbot.modules;
import cbot.testing.bot;
import cbot.testing.harness;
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

std::vector<std::string> g_log;  // one thread (threads = 1) where it is read

// ---- kinds, priorities, commands, states ----
namespace kinds {
struct [[=cbot::module("kinds")]] kinds {
  [[=cbot::on::text]] void text(context& c) { g_log.push_back("text:" + std::string(c.text())); }
  [[=cbot::on::command("ping")]] void ping(context& c) { g_log.push_back("ping[" + std::string(c.args()) + "]"); }
  [[=cbot::on::state(s::a)]] void state_a(context&) { g_log.push_back("state a"); }
  [[=cbot::on::command("go")]] task<> go(context& c);
  [[=cbot::on::command("cancel")]] void cancel(context&) { g_log.push_back("cancel"); }
  [[=cbot::on::edited]] void edited(context&) { g_log.push_back("edited"); }
  [[=cbot::on::channel_post]] void post(context&) { g_log.push_back("post"); }
  [[=cbot::on::inline_query]] void inl(context&) { g_log.push_back("inline"); }
  [[=cbot::on::update(&tg::update::my_chat_member)]] void member(context& c) { g_log.push_back(std::string(c.kind())); }
  [[=cbot::on::media(media_kind::photo)]] void photo(context&) { g_log.push_back("photo"); }
  [[=cbot::on::media]] void media(context&) { g_log.push_back("media"); }
  [[=cbot::on::update(&tg::update::callback_query)]] void cb(context& c) { g_log.push_back("cb:" + c.callback()->data.value_or("")); }
  [[=cbot::on::state(a::step::one)]] void a_one(context&) {}  // the same enum name in two namespaces: no clash
  [[=cbot::on::state(b::step::one)]] void b_one(context&) {}
};
task<> kinds::go(context& c) { co_await c.state().set(s::a); }
}  // namespace kinds

// ---- typed buttons and raw data ----
namespace typed {
int got = 0;
std::string raw;
struct [[=cbot::module("typed")]] typed {
  [[=cbot::on::button]] void count(context&, cnt c) { got = c.delta; }
  [[=cbot::on::button]] void count2(context&, new_cnt c) { got = 10 + c.step; }
  [[=cbot::on::update(&tg::update::callback_query)]] void raw_data(context& c) { raw = c.callback()->data.value_or(""); }
};
}  // namespace typed
namespace stale {
int got = 0;
struct [[=cbot::module("stale")]] stale {
  [[=cbot::on::button]] void count2(context&, new_cnt c) { got = 10 + c.step; }
};
}  // namespace stale

// ---- button data stored on the server (spec D.5) ----
namespace notes {
std::string got;
struct [[=cbot::module("notes")]] notes {
  [[=cbot::on::command("notes")]] task<> show(context& c);
  [[=cbot::on::button]] void pressed(context&, note n) { got = n.text; }
};
task<> notes::show(context& c) {
  co_await c.reply("notes", tg::keyboard{}.button("short", note{"hi"}).button("long", note{std::string(200, 'x')}));
}
}  // namespace notes

// ---- errors through middleware, context data, next() twice ----
namespace errs {
bool seen = false;
int errors = 0;
std::string role, what;
struct [[=cbot::module("errs")]] errs {
  [[=cbot::on::middleware(cbot::everywhere)]] task<> around(context& c, next n);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e);
  [[=cbot::on::command("boom")]] task<> boom(context&);
  [[=cbot::on::command("role")]] void get_role(context& c) { role = c.get<user_role>().name; }
  [[=cbot::on::command("nothing")]] void nothing(context& c) { (void)c.get<form>(); }
};
task<> errs::around(context& c, next n) {
  c.set(user_role{"admin"});
  try {
    co_await n();
  } catch (...) {
    seen = true;
    throw;
  }
}
task<> errs::failed(context&, std::exception_ptr e) {
  ++errors;
  what = describe(e);
  co_return;
}
task<> errs::boom(context&) {
  throw std::runtime_error("handler failed");
  co_return;
}
}  // namespace errs
namespace twice {
struct [[=cbot::module("twice")]] twice {
  [[=cbot::on::middleware(cbot::everywhere)]] task<> around(context& c, next n);
  [[=cbot::on::error(cbot::everywhere)]] task<> failed(context& c, std::exception_ptr e) { return errs::errs{}.failed(c, std::move(e)); }
  [[=cbot::on::text]] void text(context&) {}
};
task<> twice::around(context&, next n) {
  co_await n();
  co_await n();
}
}  // namespace twice

// ---- FSM: one read and one write per step, TTL, clear ----
namespace fsmt {
std::string name;
bool stepped = false;
struct [[=cbot::module("fsm")]] machine {
  [[=cbot::on::command("start")]] task<> start(context& c);
  [[=cbot::on::state(s::a)]] task<> on_a(context& c);
  [[=cbot::on::state(s::b)]] task<> on_b(context& c);
};
task<> machine::start(context& c) { co_await c.state().set(s::a, form{"Ann"}); }
task<> machine::on_a(context& c) {
  stepped = true;
  auto f = co_await c.state().data<form>();
  f.age = 30;
  co_await c.state().set(s::b, f);
}
task<> machine::on_b(context& c) {
  name = (co_await c.state().data<form>()).name;
  co_await c.state().clear();
}
}  // namespace fsmt

int main() {
  // ---- kinds, priorities, commands ----
  {
    testing::harness<^^kinds> t({.threads = 1, .bot_username = "me"});
    auto& bot = t.bot();
    auto run = [&](auto&& feed) {
      g_log.clear();
      feed();
      return g_log.empty() ? std::string() : g_log[0];
    };
    expect(run([&] { bot.text("/ping"); }) == "ping[]", "a command wins over the catch-all text rule");
    expect(run([&] { bot.text("/unknown"); }) == "text:/unknown", "unknown command -> on::text");
    expect(run([&] { bot.text("/ping@other_bot"); }) == "text:/ping@other_bot", "command for another bot");
    expect(run([&] { bot.text("/ping@ME arg x"); }) == "ping[arg x]", "own mention, case-insensitive, args");
    expect(run([&] { bot.text("Привет 👋"); }) == "text:Привет 👋", "utf8 intact");
    bot.text("/go");
    expect(run([&] { bot.text("hello"); }) == "state a", "a state rule wins over on::text");
    expect(run([&] { bot.text("/cancel"); }) == "cancel", "the cancel command wins over state rules");
    expect(run([&] { bot.text("/ping"); }) == "state a", "other commands do not (state rules first)");
    expect(run([&] { bot.text("x", 2, 2); }) == "text:x", "other chat: no state");

    auto edited = R"({"update_id":90,"edited_message":{"message_id":1,"date":0,"edit_date":1,
                    "chat":{"id":3,"type":"private"},"text":"/ping"}})";
    expect(run([&] { bot.feed_json(edited); }) == "edited", "edited /ping goes to on::edited, not the command");
    auto post = R"({"update_id":91,"channel_post":{"message_id":1,"date":0,"chat":{"id":-100,"type":"channel","title":"c"},
                  "text":"/ping"}})";
    expect(run([&] { bot.feed_json(post); }) == "post", "channel post -> on::channel_post only");
    auto inl = R"({"update_id":92,"inline_query":{"id":"q","from":{"id":9,"is_bot":false,"first_name":"C"},"query":"","offset":""}})";
    expect(run([&] { bot.feed_json(inl); }) == "inline", "inline_query -> on::inline_query");
    auto member = R"({"update_id":93,"my_chat_member":{"chat":{"id":-10,"type":"group","title":"g"},
                    "from":{"id":11,"is_bot":false,"first_name":"D"},"date":1,
                    "old_chat_member":{"status":"left","user":{"id":1,"is_bot":true,"first_name":"me"}},
                    "new_chat_member":{"status":"member","user":{"id":1,"is_bot":true,"first_name":"me"}}}})";
    expect(run([&] { bot.feed_json(member); }) == "my_chat_member", "on::update(&tg::update::...) for any kind");
    auto photo = R"({"update_id":94,"message":{"message_id":1,"date":0,"chat":{"id":4,"type":"private"},"caption":"c",
                   "photo":[{"file_id":"f","file_unique_id":"u","width":1,"height":1}]}})";
    expect(run([&] { bot.feed_json(photo); }) == "photo", "on::media(kind) before on::media");
    auto video = R"({"update_id":95,"message":{"message_id":1,"date":0,"chat":{"id":4,"type":"private"},
                   "video":{"file_id":"v","file_unique_id":"u","width":1,"height":1,"duration":1}}})";
    expect(run([&] { bot.feed_json(video); }) == "media", "any media");
    expect(run([&] { bot.press("data1"); }) == "cb:data1", "callback routed");
    expect(true, "same enum name in two namespaces");
  }

  // ---- typed buttons ----
  {
    testing::harness<^^typed> t({.threads = 1});
    auto& bot = t.bot();
    auto& got = typed::got;
    auto& raw = typed::raw;
    auto out = bot.press(encode_button(cnt{-1}));
    expect(got == -1, "on::button routes and decodes");
    expect(out.size() == 1 && out[0].method == "answerCallbackQuery", "unanswered callback answered automatically");
    bot.press(encode_button(new_cnt{true, 7}));
    expect(got == 17, "a second typed button");
    got = 0;
    out = bot.press(encode_button(old_cnt{true}));
    expect(got == 0 && raw == encode_button(old_cnt{true}), "with a rule for raw data, that rule takes an old button");
    out = bot.press("yes");
    expect(got == 0 && raw == "yes" && out.size() == 1, "raw callback data goes to the raw rule");
    raw.clear();
    out = bot.press(std::string(64, 'z'));  // any UTF-8 is some number; its type id is not a registered one
    expect(got == 0 && raw == std::string(64, 'z') && out.size() == 1, "long raw data goes to the raw rule untouched");
    // Any UTF-8 string is some number, and some raw strings carry a registered type's id. Raw data is
    // still raw (spec D.7).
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
        if (auto tg = peek_tag(s); tg && want(*tg)) return s;
      }
      return std::string("none");
    };
    for (auto twin : {twin_of([](button_tag_t tg) { return tg.id == button_tag<cnt>().id && tg.check != button_tag<cnt>().check; })}) {
      expect(twin != "none", "a raw string with the wanted id exists");
      raw.clear();
      out = bot.press(twin);
      expect(got == 0 && raw == twin, std::format("raw data '{}' with a typed id goes to the raw rule, got '{}'", twin, raw));
    }
  }

  // ---- an old button with no rule for raw data: out of date ----
  {
    testing::harness<^^stale> t({.threads = 1});
    auto out = t.bot().press(encode_button(old_cnt{true}));
    expect(stale::got == 0 && out.size() == 1 && out[0].method == "answerCallbackQuery" && out[0].json.contains("out of date"),
           "a button of an older schema: answered as out of date, not decoded");
  }

  // ---- button data stored on the server (spec D.5) ----
  {
    testing::harness<^^notes> t({.threads = 1});
    auto& bot = t.bot();
    auto& got = notes::got;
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

  // ---- errors through middleware, context data ----
  {
    testing::harness<^^errs> t({.threads = 1});
    auto& bot = t.bot();
    bot.text("/boom");
    expect(errs::seen && errs::errors == 1, "handler exception passes through middleware, on::error once");
    bot.text("/role");
    expect(errs::role == "admin", "c.set in middleware -> c.get in handler");
    errs::errors = 0;
    bot.text("/nothing");
    expect(errs::errors == 1, "c.get without set -> cbot::error -> on::error");
  }
  {
    testing::harness<^^twice> t({.threads = 1});
    errs::errors = 0;
    errs::what.clear();
    t.bot().text("x");
    expect(errs::errors == 1 && errs::what.contains("twice"), "next() twice -> logic_error -> on::error: " + errs::what);
  }

  // ---- FSM: one read and one write per step, TTL, clear ----
  {
    testing::harness<^^fsmt> t({.threads = 1});  // the counting wrapper is shard 0's collection
    auto& bot = t.bot();
    auto& real = *bot.data().fsm;
    auto owned = std::make_unique<counting_fsm>(real);
    auto* kv = owned.get();
    storage::collection<fsm_key, cbot::detail::fsm_record> counted("fsm", std::move(owned));
    bot.configure([&](services& s) { s.data->fsm = &counted; });
    bot.text("/start");
    kv->gets = kv->puts = 0;
    bot.text("30");
    expect(kv->gets == 1 && kv->puts == 1, std::format("dialog step: 1 get + 1 put (got {} + {})", kv->gets.load(), kv->puts.load()));
    bot.text("again");
    expect(fsmt::name == "Ann", "data kept across steps");
    expect(!bot.run(real.get({1, 1})), "clear removes the record");
  }
  {  // the FSM's TTL: dialog_timeout when storage opens
    testing::harness<^^fsmt> t({.threads = 1, .dialog_timeout = 1s});
    auto& bot = t.bot();
    fsmt::stepped = false;
    bot.text("/start");
    bot.run(cbot::sleep(1100ms));
    bot.text("again");
    expect(!fsmt::stepped, "state expires after dialog_timeout");
    bot.text("/start");
    bot.text("again");
    expect(fsmt::stepped, "state kept within dialog_timeout");
  }
  return finish();
}
