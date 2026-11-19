// Contracts on public API boundaries (spec I.7): a violation is logged and, under the enforce
// semantic of the test presets, ends the program.
import std;
import cbot.tg.api;
import cbot.testing;

using namespace cbot;

int main(int argc, char** argv) {
  if (argc > 1 && std::string_view(argv[1]) == "violate") {
    tg::keyboard{}.button("x", std::string(65, 'a'));  // callback_data is 1..64 bytes
    return 0;
  }
  auto k = tg::keyboard{}.button("x", std::string(64, 'a'));
  expect(k.build().inline_keyboard.size() == 1, "64-byte callback_data is accepted");

  auto err = std::filesystem::temp_directory_path() / "cbot_test_contracts.txt";
  int rc = std::system(std::format("\"{}\" violate 2>\"{}\"", argv[0], err.string()).c_str());
  std::ifstream in(err);
  std::string text{std::istreambuf_iterator<char>(in), {}};
  std::filesystem::remove(err);
  expect(rc != 0, std::format("violation ends the program (exit status {})", rc));
  expect(text.contains("contract violated"), "violation is logged: " + text.substr(0, 200));
  return finish();
}
