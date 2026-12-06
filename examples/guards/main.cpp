import std;
import cbot;
import examples.guards;

// Run with CBOT__MODULES__GUARDS__OWNER=<your Telegram id> to pass the guard of /admin.
int main() try {
  // cbot::antiflood is a module of the library: added as a root, it drops a user's updates beyond
  // a rate ("modules": {"antiflood": {"rate": 3, "burst": 5}}).
  return cbot::bot<^^examples::guards, ^^cbot::antiflood>(cbot::load_config()).run();
} catch (const cbot::config_error& e) {
  cbot::log::error("{}", e.what());
  return 1;
}
