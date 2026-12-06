import std;
import cbot;
import examples.storage;

int main() try {
  return cbot::bot<^^examples::storage>(cbot::load_config()).run();  // CBOT_TOKEN from the environment
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
