// Contracts on public API boundaries (spec I.7): a violation is logged and, under the enforce
// semantic of the test presets, ends the program.
import std;
import cbot.core;
import cbot.tg.api;
import cbot.testing;

using namespace cbot;

// foreign<P>::get() away from the object's home shard
task<int> get_elsewhere(std::size_t i) {
  if (i != 0) co_return 0;
  auto f = co_await on_shard(1, []() { return foreign(std::make_unique<int>(5)); });
  co_return *&f.get();  // on shard 0, the object lives on shard 1
}

int run_violation(std::string_view self, std::string_view mode, std::string_view what) {
  auto err = std::filesystem::temp_directory_path() / "cbot_test_contracts.txt";
  int rc = std::system(std::format("\"{}\" {} 2>\"{}\"", self, mode, err.string()).c_str());
  std::ifstream in(err);
  std::string text{std::istreambuf_iterator<char>(in), {}};
  std::filesystem::remove(err);
  expect(rc != 0, std::format("{}: violation ends the program (exit status {})", what, rc));
  expect(text.contains("contract violated"), std::format("{}: violation is logged: {}", what, text.substr(0, 200)));
  return rc;
}

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "violate") {
    tg::keyboard{}.button("x", std::string(65, 'a'));  // callback_data is 1..64 bytes
    return 0;
  }
  if (argc > 1 && std::string_view(argv[1]) == "violate_on_shard") {  // no shard 5 of 2
    shards s({.threads = 2});
    return s.run<int>([](std::size_t i) -> task<int> {
      if (i != 0) co_return 0;
      co_return co_await on_shard(5, [] { return 1; });
    });
  }
  if (argc > 1 && std::string_view(argv[1]) == "violate_foreign") {
    shards s({.threads = 2});
    return s.run<int>([](std::size_t i) { return get_elsewhere(i); });
  }
  auto k = tg::keyboard{}.button("x", std::string(64, 'a'));
  expect(k.build().inline_keyboard.size() == 1, "64-byte callback_data is accepted");

  run_violation(argv[0], "violate", "callback_data");
  run_violation(argv[0], "violate_foreign", "foreign::get() off its home shard");
  run_violation(argv[0], "violate_on_shard", "on_shard() to a shard that does not exist");
  return finish();
}
