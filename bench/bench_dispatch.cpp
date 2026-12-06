// Dispatch speed per kind of update (command, typed button, FSM state, text after 20 catch-all rules
// that do not match), one shard, through the static tables of one module. Until plan 5a the same
// rules were also registered through the simple API (the old bench_dispatch); the kinds, updates and
// rule order are the same.
//   bench_dispatch [updates_per_kind]   (default 16000; prints ns/update per kind)
//   CBOT_BENCH_KIND=button bench_dispatch   (one kind, for perf)
import cbot;
import cbot.json;
import cbot.testing.bot;
import cbot.modules;

using namespace cbot;

namespace bench {
// named, non-template types: a button type id is the hash of the qualified name
enum class bench_state { browsing };
struct b0 { int v = 0; };
struct b1 { int v = 0; };
struct b2 { int v = 0; };
struct b3 { int v = 0; };
struct b4 { int v = 0; };

template <int N>
bool is_nomatch(const context& c) {
  static const std::string text = std::format("nomatch{}", N);  // made once
  return c.text() == text;
}
bool is_hello(const context& c) { return c.text() == "hello"; }
bool is_in_state(const context& c) { return c.text() == "in_state"; }

struct [[=cbot::module("bench")]] rules {
  [[=cbot::on::command("c00")]] void c00(context&) {}
  [[=cbot::on::command("c01")]] void c01(context&) {}
  [[=cbot::on::command("c02")]] void c02(context&) {}
  [[=cbot::on::command("c03")]] void c03(context&) {}
  [[=cbot::on::command("c04")]] void c04(context&) {}
  [[=cbot::on::command("c05")]] void c05(context&) {}
  [[=cbot::on::command("c06")]] void c06(context&) {}
  [[=cbot::on::command("c07")]] void c07(context&) {}
  [[=cbot::on::command("c08")]] void c08(context&) {}
  [[=cbot::on::command("c09")]] void c09(context&) {}
  [[=cbot::on::command("c10")]] void c10(context&) {}
  [[=cbot::on::command("c11")]] void c11(context&) {}
  [[=cbot::on::command("c12")]] void c12(context&) {}
  [[=cbot::on::command("c13")]] void c13(context&) {}
  [[=cbot::on::command("c14")]] void c14(context&) {}
  [[=cbot::on::command("c15")]] void c15(context&) {}
  [[=cbot::on::command("c16")]] void c16(context&) {}
  [[=cbot::on::command("c17")]] void c17(context&) {}
  [[=cbot::on::command("c18")]] void c18(context&) {}
  [[=cbot::on::command("c19")]] void c19(context&) {}
  [[=cbot::on::button]] void p0(context&, b0) {}
  [[=cbot::on::button]] void p1(context&, b1) {}
  [[=cbot::on::button]] void p2(context&, b2) {}
  [[=cbot::on::button]] void p3(context&, b3) {}
  [[=cbot::on::button]] void p4(context&, b4) {}
  [[=cbot::on::command("enter")]] task<> enter(context& c);
  [[=cbot::on::state(bench_state::browsing), =cbot::guard<&is_in_state>{}]] void browsing(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<0>>{}]] void t00(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<1>>{}]] void t01(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<2>>{}]] void t02(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<3>>{}]] void t03(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<4>>{}]] void t04(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<5>>{}]] void t05(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<6>>{}]] void t06(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<7>>{}]] void t07(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<8>>{}]] void t08(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<9>>{}]] void t09(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<10>>{}]] void t10(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<11>>{}]] void t11(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<12>>{}]] void t12(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<13>>{}]] void t13(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<14>>{}]] void t14(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<15>>{}]] void t15(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<16>>{}]] void t16(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<17>>{}]] void t17(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<18>>{}]] void t18(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_nomatch<19>>{}]] void t19(context&) {}
  [[=cbot::on::text, =cbot::guard<&is_hello>{}]] void hello(context&) {}
};
task<> rules::enter(context& c) { co_await c.state().set(bench_state::browsing); }
}  // namespace bench
using namespace bench;

namespace {

constexpr int chats = 1000;
constexpr int batch = 1000;

std::string message_json(std::int64_t id, std::int64_t chat, std::string_view text) {
  return std::format(R"({{"update_id":{},"message":{{"message_id":{},"date":0,"chat":{{"id":{},"type":"private"}},)"
                     R"("from":{{"id":{},"is_bot":false,"first_name":"U"}},"text":{}}}}})",
                     id, id, chat, chat, json::serialize(std::string(text)));
}

std::string callback_json(std::int64_t id, std::int64_t chat, std::string_view data) {
  return std::format(R"({{"update_id":{},"callback_query":{{"id":"cb{}","from":{{"id":{},"is_bot":false,"first_name":"U"}},)"
                     R"("chat_instance":"ci","data":{},"message":{{"message_id":{},"date":0,"chat":{{"id":{},"type":"private"}},)"
                     R"("from":{{"id":42,"is_bot":true,"first_name":"bot"}},"text":"b"}}}}}})",
                     id, id, chat, json::serialize(std::string(data)), id, chat);
}

std::vector<tg::update> parse_all(const std::vector<std::string>& raw) {
  std::vector<tg::update> out;
  out.reserve(raw.size());
  for (auto& r : raw) out.push_back(*json::parse<tg::update>(r));
  return out;
}

// Feeds `total` updates, cycling through the prepared pool (a parsed tg::update is large: a pool of
// `chats` keeps memory bounded); every copy gets a fresh update_id.
double run_kind(testing::fake_bot& b, const std::vector<tg::update>& pool, std::size_t total) {
  static std::int64_t next_id = 10'000'000;
  auto t0 = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < total; i += batch) {
    for (std::size_t j = i; j < std::min(i + batch, total); ++j) {
      tg::update u = pool[j % pool.size()];
      u.update_id = next_id++;
      b.dispatch().push(std::move(u), "{}");
    }
    auto tb = std::chrono::steady_clock::now();
    b.settle();
    if (std::getenv("CBOT_BENCH_TRACE"))  // per-batch settle time, to spot slowdowns
      std::println(std::cerr, "batch {:7}: {:6.1f} ms", i,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tb).count());
  }
  auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
  return ns / double(total);
}

}  // namespace

int main(int argc, char** argv) {
  const int n = argc > 1 ? std::atoi(argv[1]) : 16000;
  testing::fake_bot b({.modules = &modules::tables<^^bench>::rules});
  modules::shard_set<^^bench> set(modules::shard_env{.api = &b.env().api, .db = &b.db()});
  b.configure([&](services& s) { s.modules = &set; });
  std::int64_t id = 1;
  std::vector<std::string> cmd_raw, btn_raw, state_raw, text_raw, enter_raw;
  for (int i = 0; i < chats; ++i) {  // pool: one update per chat and kind
    auto chat = 1 + i;
    cmd_raw.push_back(message_json(id++, chat, "/c19"));
    btn_raw.push_back(callback_json(id++, chat, encode_button(b4{i})));
    state_raw.push_back(message_json(id++, 100'000 + chat, "in_state"));
    text_raw.push_back(message_json(id++, chat, "hello"));
  }
  for (int c = 1; c <= chats; ++c) enter_raw.push_back(message_json(id++, 100'000 + c, "/enter"));
  auto cmd = parse_all(cmd_raw), bt = parse_all(btn_raw), st = parse_all(state_raw), tx = parse_all(text_raw);
  { auto enter = parse_all(enter_raw); run_kind(b, enter, enter.size()); }  // put the state chats into bench_state::browsing

  std::println("updates per kind: {}", n);
  // CBOT_BENCH_KIND=button: only that kind (for perf)
  auto only = std::string_view(std::getenv("CBOT_BENCH_KIND") ? std::getenv("CBOT_BENCH_KIND") : "");
  auto kind = [&](std::string_view name, const std::vector<tg::update>& pool) {
    if (only.empty() || only == name) std::println("{:8} {:8.0f} ns/update", name, run_kind(b, pool, std::size_t(n)));
  };
  kind("command", cmd);
  kind("button", bt);
  kind("state", st);
  kind("text", tx);
}
