import std;
import cbot;
import examples.buttons;

int main() try {
  cbot::config cfg = cbot::load_config();  // CBOT_TOKEN, and CBOT_BUTTON_SECRET if set
  if (cfg.button_secret.empty()) {
    // Signed buttons need a key. A random one per run keeps this example to one variable, but buttons
    // signed before a restart then fail the check: a real bot sets button_secret in its config.
    std::random_device rd;
    for (int i = 0; i < 32; ++i) cfg.button_secret += "0123456789abcdef"[rd() % 16];
  }
  return cbot::bot<^^examples::buttons>(std::move(cfg)).run();
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
