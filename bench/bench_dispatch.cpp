// Dispatch cost per update kind through the real dispatcher + router (fake Bot API, memory storage).
// Updates are parsed once up front; the timed part is dispatcher::push + running the loop until idle.
//   bench_dispatch [updates_per_kind]   (default 16000; prints ns/update per kind; CBOT_BENCH_TRACE=1: per-batch times)
import cbot;
import cbot.json;
import cbot.testing.bot;

using namespace cbot;

namespace bench {
// named, non-template types: router::on_callback<T> needs a qualified name for T
enum class bench_state { browsing };
struct b0 { static constexpr std::string_view callback_prefix = "p0"; int v = 0; };
struct b1 { static constexpr std::string_view callback_prefix = "p1"; int v = 0; };
struct b2 { static constexpr std::string_view callback_prefix = "p2"; int v = 0; };
struct b3 { static constexpr std::string_view callback_prefix = "p3"; int v = 0; };
struct b4 { static constexpr std::string_view callback_prefix = "p4"; int v = 0; };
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
  const int n = argc > 1 ? std::atoi(argv[1]) : 16000;  // phase-3 code stalls past ~30 s of load (plan journal D1/D2)
  testing::fake_bot b;
  auto& r = b.routes();
  // 20 distinct commands (command_name is consteval, so they are spelled out)
  r.command("c00", [](context&) {}).command("c01", [](context&) {}).command("c02", [](context&) {})
      .command("c03", [](context&) {}).command("c04", [](context&) {}).command("c05", [](context&) {})
      .command("c06", [](context&) {}).command("c07", [](context&) {}).command("c08", [](context&) {})
      .command("c09", [](context&) {}).command("c10", [](context&) {}).command("c11", [](context&) {})
      .command("c12", [](context&) {}).command("c13", [](context&) {}).command("c14", [](context&) {})
      .command("c15", [](context&) {}).command("c16", [](context&) {}).command("c17", [](context&) {})
      .command("c18", [](context&) {}).command("c19", [](context&) {});
  r.on_callback<b0>([](context&, b0) {});
  r.on_callback<b1>([](context&, b1) {});
  r.on_callback<b2>([](context&, b2) {});
  r.on_callback<b3>([](context&, b3) {});
  r.on_callback<b4>([](context&, b4) {});
  r.command("enter", [](context& c) -> task<> { co_await c.state().set(bench_state::browsing); });
  r.on_state(bench_state::browsing, [](context&) {}, F::text_is("in_state"));
  for (int i = 0; i < 20; ++i) r.on_text([](context&) {}, F::text_is(std::format("nomatch{}", i)));
  r.on_text([](context&) {}, F::text_is("hello"));

  std::int64_t id = 1;
  std::vector<std::string> cmd_raw, btn_raw, state_raw, text_raw, enter_raw;
  for (int i = 0; i < chats; ++i) {  // pool: one update per chat and kind
    auto chat = 1 + i;
    cmd_raw.push_back(message_json(id++, chat, "/c19"));
    btn_raw.push_back(callback_json(id++, chat, tg::encode_callback(b4{i})));
    state_raw.push_back(message_json(id++, 100'000 + chat, "in_state"));
    text_raw.push_back(message_json(id++, chat, "hello"));
  }
  for (int c = 1; c <= chats; ++c) enter_raw.push_back(message_json(id++, 100'000 + c, "/enter"));
  auto cmd = parse_all(cmd_raw), bt = parse_all(btn_raw), st = parse_all(state_raw), tx = parse_all(text_raw);
  { auto enter = parse_all(enter_raw); run_kind(b, enter, enter.size()); }  // put the state chats into bench_state::browsing

  std::println("updates per kind: {}", n);
  std::println("command  {:8.0f} ns/update", run_kind(b, cmd, std::size_t(n)));
  std::println("button   {:8.0f} ns/update", run_kind(b, bt, std::size_t(n)));
  std::println("state    {:8.0f} ns/update", run_kind(b, st, std::size_t(n)));
  std::println("text     {:8.0f} ns/update", run_kind(b, tx, std::size_t(n)));
}
