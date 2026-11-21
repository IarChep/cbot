// fuzz_smoke (spec H.4): every parser of external data gets 10^5 mutated inputs with a fixed seed.
// A target must never crash or trip a sanitizer; it only accepts or rejects. Long runs: AFL++
// (afl-g++-fast) on the same fuzz_* functions.
import std;
import cbot.testing;
import cbot.button;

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

}  // namespace

int main() {
  set_button_secret("fuzz");
  driver d(button_seeds());
  auto ran = d.run(100'000, fuzz_button);
  expect(ran == 100'000 && g_broken == 0 && g_decoded > 100,
         std::format("fuzz_button: {} inputs, {} decoded, {} not re-encoded alike", ran, g_decoded, g_broken));
  std::println("fuzz_button: {} inputs, {} decoded", ran, g_decoded);
  return finish();
}
