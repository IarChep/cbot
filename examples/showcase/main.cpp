import std;
import cbot;
import examples.showcase;

int main() try {
  cbot::config cfg = cbot::load_config();  // CBOT_TOKEN, and CBOT_BUTTON_SECRET if set
  if (cfg.button_secret.empty()) {
    // Signed buttons need a key. A random one per run keeps this example to one variable, but buttons
    // signed before a restart then fail the check: a real bot sets button_secret in its config.
    std::random_device rd;
    for (int i = 0; i < 32; ++i) cfg.button_secret += "0123456789abcdef"[rd() % 16];
  }
  // Every module under namespace examples, and antiflood. expect_modules(11): a module whose
  // export import is forgotten in showcase.cppm is a compile error, not a silently missing feature.
  return cbot::bot<^^examples, ^^cbot::antiflood, cbot::expect_modules(11)>(std::move(cfg)).run();
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
