// Compact button data (spec part D): numbers, text coding, schema, tag, codec.
import std;
import cbot.testing;
import cbot.button.bignum;
import cbot.button.text;
import cbot.button.schema;
import cbot.button;
import cbot.button.hmac;

using namespace cbot;
using cbot::detail::big;

namespace {

big random_below(std::mt19937_64& rng, const big& limit) {
  // a random number of random bit length below `limit`
  auto bits = limit.bit_length();
  big v;
  std::size_t want = std::uniform_int_distribution<std::size_t>(1, bits)(rng);
  for (std::size_t i = 0; i < want; ++i) v = v.mul_add(2, rng() & 1);
  while (!(v < limit)) v = v.divmod(2).first;
  return v;
}

bool valid_utf8(std::string_view s) { return button_text::decode(s, alphabet::utf8).has_value(); }

void numbers() {
  big a(1);
  for (int i = 0; i < 50; ++i) a = a.mul_add(1000, 7);  // 1000^50 < 2^500
  big b = a;
  std::uint64_t r = 0;
  for (int i = 0; i < 50; ++i) {
    auto [q, rem] = b.divmod(1000);
    expect(rem == 7, "big: divmod gives back what mul_add added");
    b = q;
    r += rem;
  }
  expect(b == big(1) && r == 350, "big: round trip of 50 digits");
  expect(big(0).bit_length() == 0 && big(1).bit_length() == 1 && big(255).bit_length() == 8, "big: bit_length");
  expect(big(5) - big(3) == big(2) && big(3) + big(4) == big(7) && big(2) < big(3), "big: + - <");
  big max_word(~0ull);
  expect((max_word + big(1)).bit_length() == 65, "big: carry into the next word");
  expect_throws<std::length_error>([] {
    big x(1);
    for (int i = 0; i < 513; ++i) x = x.mul_add(2, 0);
  }, "big: more than 512 bits");
}

void capacities() {
  // 2^459 <= capacity(utf8) < 2^460 (459.06 bits), ascii 448.01, printable 420.47
  expect(button_text::capacity(alphabet::utf8).bit_length() == 460, "capacity utf8: 459 bits");
  expect(button_text::capacity(alphabet::ascii).bit_length() == 449, "capacity ascii: 448 bits");
  expect(button_text::capacity(alphabet::printable).bit_length() == 421, "capacity printable: 420 bits");
}

void round_trips() {
  std::mt19937_64 rng(42);
  for (auto a : {alphabet::utf8, alphabet::ascii, alphabet::printable}) {
    auto cap = button_text::capacity(a);
    std::vector<big> ns{big(0), big(1), big(94), big(95), big(127), big(128), cap - big(1)};
    big edge;  // first number of each length, and the one before it
    for (std::size_t len = 1; len <= 64; ++len) {
      edge = edge + button_text::count(a, len);
      ns.push_back(edge - big(1));
      if (edge < cap) ns.push_back(edge);
    }
    for (int i = 0; i < 10'000; ++i) ns.push_back(random_below(rng, cap));
    int bad = 0, too_long = 0, not_text = 0;
    for (auto& n : ns) {
      auto s = button_text::encode(n, a);
      if (s.empty() || s.size() > 64) ++too_long;
      if (a == alphabet::utf8 ? !valid_utf8(s) : !button_text::decode(s, a)) ++not_text;
      auto back = button_text::decode(s, a);
      if (!back || !(*back == n)) ++bad;
    }
    expect(bad == 0 && too_long == 0 && not_text == 0,
           std::format("round trip ({}): {} wrong, {} of bad length, {} not valid text", int(a), bad, too_long, not_text));
    // the shortest length: the first number of length L encodes in exactly L bytes
    big first;
    bool shortest = true;
    for (std::size_t len = 1; len <= 64; ++len) {
      if (button_text::encode(first, a).size() != len) shortest = false;
      first = first + button_text::count(a, len);
    }
    expect(shortest, std::format("shortest length ({})", int(a)));
    expect_throws<std::length_error>([&] { (void)button_text::encode(cap, a); }, "encode: capacity does not fit");
  }
}

void rejects() {
  auto bad = [](std::string_view s, alphabet a = alphabet::utf8) { return !button_text::decode(s, a).has_value(); };
  expect(bad(""), "decode: empty");
  expect(bad(std::string(65, 'a')), "decode: 65 bytes");
  expect(bad("\xC0\x80"), "decode: overlong NUL");
  expect(bad("\xE0\x80\x80"), "decode: overlong 3 bytes");
  expect(bad("\xF0\x80\x80\x80"), "decode: overlong 4 bytes");
  expect(bad("\xED\xA0\x80"), "decode: surrogate");
  expect(bad("\xF4\x90\x80\x80"), "decode: above U+10FFFF");
  expect(bad("\xE2\x82"), "decode: cut sequence");
  expect(bad("\x80"), "decode: lone continuation byte");
  expect(bad("\xFF"), "decode: 0xFF");
  expect(bad("\x7F", alphabet::printable), "decode: DEL is not printable");
  expect(bad("\x1F", alphabet::printable), "decode: control is not printable");
  expect(bad("\xC3\xA9", alphabet::ascii), "decode: non-ASCII for ascii");
  expect(!bad(std::string(64, '\0')), "decode: 64 NULs are valid utf8");
  expect(!bad(std::string(64, 'z'), alphabet::printable), "decode: 64 printable");
}

// ---- task 2: schema from the type ----

struct open_book {
  [[=cbot::range(1, 1'000'000)]] std::int32_t book;
  [[=cbot::range(1, 999)]] std::int16_t page;
  bool operator==(const open_book&) const = default;
};
enum class sort_by { title, author, year, rating };
struct catalog_page {  // spec D.1: 49.5 bits
  [[=cbot::range(0, 99'999)]] std::int32_t author;
  [[=cbot::range(0, 999'999)]] std::int32_t book;
  [[=cbot::range(0, 999)]] std::int16_t page;
  sort_by sort;
  bool desc;
};
struct inner {
  bool flag;
  std::int8_t small;  // no range: the tail
  bool operator==(const inner&) const = default;
};
struct everything {
  bool b;
  sort_by e;
  std::optional<int> oi;
  [[=cbot::range(0, 9)]] std::array<std::uint8_t, 3> digits;
  std::variant<std::monostate, open_book, sort_by, inner> v;
  [[=cbot::max_len(12)]] std::string name;
  std::int64_t i64;
  std::uint64_t u64;
  [[=cbot::range(-5, 5)]] std::optional<std::int16_t> maybe;
  std::optional<inner> oin;
  bool operator==(const everything&) const = default;
};

// string_view::find is not a constant expression under -fsanitize=undefined (it null-checks the pointer)
consteval bool contains(std::string_view s, std::string_view part) {
  for (std::size_t i = 0; i + part.size() <= s.size(); ++i)
    if (s.substr(i, part.size()) == part) return true;
  return false;
}

struct with_float { float x; };
struct with_string { std::string s; };
struct with_pointer { int* p; };
struct with_view { std::string_view sv; };
struct nested_bad { open_book ok; with_float bad; };
static_assert(cbot::button_data<open_book> && cbot::button_data<catalog_page> && cbot::button_data<everything>);
static_assert(!cbot::button_data<with_float> && !cbot::button_data<with_string> && !cbot::button_data<with_pointer> &&
              !cbot::button_data<with_view> && !cbot::button_data<nested_bad>);
static_assert(contains(button_schema::error<nested_bad>(), "bad.x"), "the error names the field path");
static_assert(contains(button_schema::error<with_string>(), "max_len"));
static_assert(contains(button_schema::error<with_float>(), "scale"));

template <class T>
bool round_trip(const T& v) {
  auto back = button_schema::unpack<T>(button_schema::pack(v));
  return back && *back == v;
}

void schema() {
  big d(100'000);
  d = d.mul(big(1'000'000)).mul(big(1000)).mul(big(4)).mul(big(2));
  expect(button_schema::domain<catalog_page>() == d, "domain of the spec example");
  expect(button_schema::max_bits<catalog_page>() == 50, std::format("catalog_page: 50 bits, got {}", button_schema::max_bits<catalog_page>()));
  expect(button_schema::max_bits<open_book>() == 30, std::format("open_book: 30 bits, got {}", button_schema::max_bits<open_book>()));

  auto ob = [](open_book a, open_book b) { return a.book == b.book && a.page == b.page; };
  for (auto v : {open_book{1, 1}, open_book{1'000'000, 999}, open_book{7, 3}}) {
    auto back = button_schema::unpack<open_book>(button_schema::pack(v));
    expect(back && ob(*back, v), std::format("open_book {} {} round trip", v.book, v.page));
  }
  expect_throws<std::out_of_range>([] { (void)button_schema::pack(open_book{0, 1}); }, "pack: value below range");
  expect_throws<std::out_of_range>([] { (void)button_schema::pack(open_book{1, 1000}); }, "pack: value above range");

  std::vector<everything> vs;
  everything base{.b = false, .e = sort_by::title, .oi = std::nullopt, .digits = {0, 0, 0}, .v = std::monostate{},
                  .name = "", .i64 = 0, .u64 = 0, .maybe = std::nullopt, .oin = std::nullopt};
  vs.push_back(base);
  auto top = base;
  top.b = true;
  top.e = sort_by::rating;
  top.oi = std::numeric_limits<int>::min();
  top.digits = {9, 9, 9};
  top.v = inner{true, -128};
  top.name = "twelve bytes";
  top.i64 = std::numeric_limits<std::int64_t>::min();
  top.u64 = std::numeric_limits<std::uint64_t>::max();
  top.maybe = -5;
  top.oin = inner{false, 127};
  vs.push_back(top);
  auto mid = base;
  mid.oi = std::numeric_limits<int>::max();
  mid.v = open_book{1'000'000, 1};
  mid.name = std::string("\0\xff", 2);
  mid.i64 = std::numeric_limits<std::int64_t>::max();
  mid.maybe = 5;
  vs.push_back(mid);
  auto alt = base;
  alt.v = sort_by::year;
  alt.i64 = -1;
  alt.u64 = 1;
  vs.push_back(alt);
  int bad = 0;
  for (auto& v : vs)
    if (!round_trip(v)) ++bad;
  expect(bad == 0, std::format("everything: {} of {} values did not round trip", bad, vs.size()));
  expect_throws<std::length_error>([&] {
    auto v = base;
    v.name = "thirteen byte";
    (void)button_schema::pack(v);
  }, "pack: string longer than max_len");
  // a tail that does not parse, or a tail where the type has none, is rejected
  expect(!button_schema::unpack<open_book>(button_schema::domain<open_book>()).has_value(), "unpack: extra tail rejected");
}

// ---- task 3: tag, codec, forged data ----

struct [[=cbot::button_id(77)]] v1 {
  [[=cbot::range(0, 9)]] int a;
};
struct [[=cbot::button_id(77)]] v2 {  // v1 with one more field: same id, another schema
  [[=cbot::range(0, 9)]] int a;
  bool b;
};
struct narrow {
  [[=cbot::range(0, 2)]] int x;
  bool operator==(const narrow&) const = default;
};

void codec() {
  static_assert(cbot::button_tag<v1>().id == 77 && cbot::button_tag<v2>().id == 77);
  static_assert(cbot::button_tag<v1>().check != cbot::button_tag<v2>().check, "the schema check tells them apart");
  static_assert(cbot::button_tag<open_book>().id != 0, "id 0 is kept for data stored on the server");
  static_assert(cbot::button_tag<open_book>().id != cbot::button_tag<catalog_page>().id);

  for (auto a : {alphabet::utf8, alphabet::ascii, alphabet::printable}) {
    auto t = encode_button(open_book{7, 3}, a);
    auto r = decode_button<open_book>(t, a);
    expect(r.status == button_status::ok && r.value && *r.value == open_book{7, 3}, std::format("open_book round trip ({})", int(a)));
    auto tag = peek_tag(t, a);
    expect(tag && tag->id == cbot::button_tag<open_book>().id, "peek_tag reads the type id");
  }
  expect(encode_button(open_book{7, 3}, alphabet::utf8).size() <= 9, "open_book{7, 3}: at most 9 bytes");
  everything e{.b = true, .e = sort_by::year, .oi = 5, .digits = {1, 2, 3}, .v = inner{true, 5}, .name = "abc",
               .i64 = -77, .u64 = 1u << 20, .maybe = 2, .oin = std::nullopt};
  auto te = encode_button(e, alphabet::utf8);
  auto re = decode_button<everything>(te, alphabet::utf8);
  expect(re.status == button_status::ok && re.value && *re.value == e, "everything round trip");

  auto old = encode_button(v1{4}, alphabet::utf8);
  expect(decode_button<v2>(old, alphabet::utf8).status == button_status::stale, "a changed schema: stale, not wrong values");
  expect(decode_button<open_book>(old, alphabet::utf8).status == button_status::invalid, "another type: invalid");
  expect(decode_button<open_book>("yes", alphabet::utf8).status == button_status::invalid, "a raw string: invalid");

  std::mt19937_64 rng(7);
  int ok = 0;
  for (int i = 0; i < 100'000; ++i) {
    std::string junk(std::size_t(rng() % 65), '\0');
    for (auto& c : junk) c = char(rng() % (i % 2 ? 128 : 256));  // half ASCII, so many are valid text
    if (decode_button<narrow>(junk, alphabet::utf8).status == button_status::ok) ++ok;
  }
  expect(ok == 0, std::format("random bytes: {} decoded as a narrow button", ok));
}

// ---- task 4: signed buttons ----

std::string hex(std::span<const std::uint8_t> b) {
  std::string out;
  for (auto c : b) out += std::format("{:02x}", c);
  return out;
}
std::vector<std::uint8_t> bytes(std::string_view s) { return {s.begin(), s.end()}; }
std::vector<std::uint8_t> repeat(std::uint8_t c, std::size_t n) { return std::vector<std::uint8_t>(n, c); }

struct [[=cbot::signed_button{}]] approve {
  std::int64_t review;
  bool operator==(const approve&) const = default;
};

void signing() {
  using cbot::hmac::sha256;
  using cbot::hmac::hmac_sha256;
  expect(hex(sha256(bytes("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
  expect(hex(sha256(bytes(""))) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 empty");
  expect(hex(sha256(repeat('a', 1'000'000))) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "sha256 1M a");
  struct rfc { std::vector<std::uint8_t> key, data; std::string_view mac; };
  std::vector<std::uint8_t> k25;
  for (std::uint8_t i = 1; i <= 25; ++i) k25.push_back(i);
  std::vector<rfc> cases{
      {repeat(0x0b, 20), bytes("Hi There"), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
      {bytes("Jefe"), bytes("what do ya want for nothing?"), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"},
      {repeat(0xaa, 20), repeat(0xdd, 50), "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"},
      {k25, repeat(0xcd, 50), "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"},
      {repeat(0xaa, 131), bytes("Test Using Larger Than Block-Size Key - Hash Key First"),
       "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"},
      {repeat(0xaa, 131),
       bytes("This is a test using a larger than block-size key and a larger than block-size data. The key needs to be "
             "hashed before being used by the HMAC algorithm."),
       "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"}};
  int i = 0;
  for (auto& c : cases) expect(hex(hmac_sha256(c.key, c.data)) == c.mac, std::format("RFC 4231 case #{}", ++i));

  set_button_secret("");
  expect_throws<std::logic_error>([] { (void)encode_button(approve{123}); }, "signed button without a secret");
  set_button_secret("s3cret");
  auto t = encode_button(approve{123});
  auto r = decode_button<approve>(t);
  expect(r.status == button_status::ok && r.value && r.value->review == 123, "signed round trip");
  // a forged review id: the same text with another value, signed with another key
  set_button_secret("other");
  auto forged = encode_button(approve{124});
  set_button_secret("s3cret");
  expect(decode_button<approve>(forged).status == button_status::invalid, "signed with another key: invalid");
  // flip one bit of the number behind the text
  auto n = *button_text::decode(t, button_alphabet());
  auto flipped = button_text::encode(n.mul_add(1, 1u << 20), button_alphabet());
  expect(decode_button<approve>(flipped).status != button_status::ok, "one bit changed: rejected");
  set_button_secret("");
}

}  // namespace

int main() {
  numbers();
  capacities();
  round_trips();
  rejects();
  schema();
  codec();
  signing();
  return finish();
}
