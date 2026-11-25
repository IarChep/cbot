// fuzz_smoke (spec H.4): every parser of external data gets 10^5 mutated inputs with a fixed seed.
// A target must never crash or trip a sanitizer; it only accepts or rejects. Long runs: AFL++
// (afl-g++-fast) on the same fuzz_* functions.
import std;
import cbot.testing;
import cbot.button;
import cbot.json;
import cbot.error;
import cbot.config;
import cbot.http.message;
import cbot.storage.providers.redis;
import cbot.tg.api;
import cbot.bot.handler;

using namespace cbot;

namespace {

// Mutations of the seeds: flip, insert, erase, overwrite, truncate, splice of two seeds.
class driver {
 public:
  explicit driver(std::vector<std::string> seeds) : seeds_(std::move(seeds)) {}

  template <class Target>
  std::size_t run(std::size_t iterations, Target target) {
    std::size_t ran = 0;
    for (std::size_t i = 0; i < iterations; ++i) {
      auto in = mutate(seeds_[rng_() % seeds_.size()]);
      target(std::span(reinterpret_cast<const std::byte*>(in.data()), in.size()));
      ++ran;
    }
    return ran;
  }

 private:
  std::string mutate(std::string s) {
    int n = 1 + int(rng_() % 4);
    for (int k = 0; k < n; ++k) {
      auto pos = s.empty() ? 0 : std::size_t(rng_() % s.size());
      switch (rng_() % 6) {
        case 0:
          if (!s.empty()) s[pos] = char(s[pos] ^ (1 << (rng_() % 8)));
          break;
        case 1: s.insert(s.begin() + std::ptrdiff_t(pos), char(rng_())); break;
        case 2:
          if (!s.empty()) s.erase(pos, 1);
          break;
        case 3:
          if (!s.empty()) s[pos] = char(rng_());
          break;
        case 4: s.resize(pos); break;
        default: {
          auto& o = seeds_[rng_() % seeds_.size()];
          s = s.substr(0, pos) + o.substr(o.empty() ? 0 : std::size_t(rng_() % o.size()));
        }
      }
    }
    return s;
  }

  std::vector<std::string> seeds_;
  std::mt19937_64 rng_{20261121};
};

// ---- target: callback_data -> typed button ----

enum class mode { list, grid };
struct page {
  [[=cbot::range(1, 100'000)]] std::int32_t item;
  mode m;
  std::optional<std::int64_t> cursor;
  [[=cbot::max_len(8)]] std::string q;
  bool operator==(const page&) const = default;
};
struct pick {
  std::variant<std::monostate, page, bool> v;
  [[=cbot::range(0, 9)]] std::array<std::uint8_t, 4> digits;
  bool operator==(const pick&) const = default;
};
struct [[=cbot::signed_button{}]] grant {
  std::uint64_t id;
  bool operator==(const grant&) const = default;
};

int g_decoded = 0;  // inputs some type accepted (the run is not only rejections)
int g_broken = 0;  // decoded, but encoding the value again gave other text (the coding is a bijection)

template <class T>
void decode_as(std::string_view data, alphabet a) {
  auto d = decode_button<T>(data, a);
  if (d.status != button_status::ok) return;
  ++g_decoded;
  if (encode_button(*d.value, a) != data) ++g_broken;
}

void fuzz_button(std::span<const std::byte> in) {
  std::string_view data(reinterpret_cast<const char*>(in.data()), in.size());
  for (auto a : {alphabet::utf8, alphabet::ascii, alphabet::printable}) {
    (void)peek_tag(data, a);
    decode_as<page>(data, a);
    decode_as<pick>(data, a);
    decode_as<grant>(data, a);
  }
}

std::vector<std::string> button_seeds() {
  std::vector<std::string> s{"", "yes", std::string(64, 'z'), std::string(64, '\0'), "\xF4\x8F\xBF\xBF"};
  for (auto a : {alphabet::utf8, alphabet::ascii, alphabet::printable}) {
    s.push_back(encode_button(page{1, mode::list, std::nullopt, ""}, a));
    s.push_back(encode_button(page{100'000, mode::grid, -1, "12345678"}, a));
    s.push_back(encode_button(pick{page{7, mode::grid, 1ll << 40, "q"}, {9, 0, 9, 0}}, a));
    s.push_back(encode_button(pick{true, {1, 2, 3, 4}}, a));
    s.push_back(encode_button(grant{~0ull}, a));
  }
  return s;
}

// ---- the other parsers of external data (spec H.4) ----

std::string_view text_of(std::span<const std::byte> in) { return {reinterpret_cast<const char*>(in.data()), in.size()}; }

void fuzz_update(std::span<const std::byte> in) {  // what Telegram sends (polling and webhook)
  auto u = json::parse<tg::update>(text_of(in));
  if (u) (void)json::serialize(*u);
}

void fuzz_http(std::span<const std::byte> in) {  // the webhook server's requests, the client's responses
  http::request rq;
  (void)http::parse_request(text_of(in), rq, 1 << 16);
  http::response rs;
  (void)http::parse_response(text_of(in), rs, 1 << 16);
  for (auto [name, value] : http::header_lines(text_of(in))) (void)name.size(), (void)value.size();
}

void fuzz_resp(std::span<const std::byte> in) {  // Redis replies
  storage::resp_value v;
  (void)storage::resp_parse(text_of(in), v);
}

struct ban_args {
  std::string who;
  [[=cbot::range(1, 720)]] std::optional<int> hours;
  std::optional<std::string> reason;
};
void fuzz_args(std::span<const std::byte> in) {  // command arguments typed by users
  (void)cbot::detail::parse_args<int, double, std::string>(text_of(in));
  (void)cbot::detail::parse_args<std::int64_t, std::optional<std::uint8_t>>(text_of(in));
  (void)cbot::detail::parse_struct<ban_args>(text_of(in));
}

void fuzz_config(std::span<const std::byte> in) {  // config.json, checked and reported, never crashing
  auto env = [](std::string_view) -> std::optional<std::string> { return std::string("0:token"); };
  try {
    (void)parse_config(text_of(in), env);
  } catch (const config_error&) {
  }
}

std::vector<std::string> update_seeds() {
  return {R"({"update_id":1,"message":{"message_id":2,"date":3,"chat":{"id":4,"type":"private"},"from":{"id":4,"is_bot":false,"first_name":"A"},"text":"/start x"}})",
          R"({"update_id":5,"callback_query":{"id":"c","from":{"id":4,"is_bot":false,"first_name":"A"},"chat_instance":"i","data":"\u0000\u00ff"}})",
          R"({"update_id":6,"edited_message":{"message_id":2,"date":3,"chat":{"id":-100,"type":"supergroup","title":"g"},"photo":[{"file_id":"f","file_unique_id":"u","width":1,"height":1}]}})",
          "{}", "[]", "null"};
}

int g_ran = 0;
template <class F>
void run_target(std::string_view name, std::vector<std::string> seeds, F target) {
  driver d(std::move(seeds));
  auto ran = d.run(100'000, target);
  g_ran += int(ran);
  expect(ran == 100'000, std::format("{}: 100000 inputs", name));
}

}  // namespace

int main() {
  set_button_secret("fuzz");
  driver d(button_seeds());
  auto ran = d.run(100'000, fuzz_button);
  expect(ran == 100'000 && g_broken == 0 && g_decoded > 100,
         std::format("fuzz_button: {} inputs, {} decoded, {} not re-encoded alike", ran, g_decoded, g_broken));
  std::println("fuzz_button: {} inputs, {} decoded", ran, g_decoded);
  run_target("fuzz_update", update_seeds(), fuzz_update);
  run_target("fuzz_http",
             {"POST /hook HTTP/1.1\r\nHost: a\r\nContent-Length: 2\r\nX-Telegram-Bot-Api-Secret-Token: s\r\n\r\n{}",
              "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n",
              "HTTP/1.1 429 Too Many\r\nContent-Length: 0\r\n\r\n", "GET / HTTP/1.0\r\n\r\n"},
             fuzz_http);
  run_target("fuzz_resp", {"+OK\r\n", "$3\r\nabc\r\n", "*2\r\n:1\r\n$-1\r\n", "-ERR x\r\n", "*1\r\n*1\r\n:5\r\n"}, fuzz_resp);
  run_target("fuzz_args", {"1 2.5 rest of line", "-9223372036854775808 255", "@bob 24 spam", "", "  x  "}, fuzz_args);
  run_target("fuzz_config",
             {R"({"token":"t","threads":4,"storage":"memory","modules":{"a":{"enabled":false}}})", R"({"threads":"auto"})",
              R"({"callback_alphabet":"utf8","handler_timeout_s":5})", "{"},
             fuzz_config);
  return finish();
}
