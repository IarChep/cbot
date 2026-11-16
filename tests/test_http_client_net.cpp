import std;
import cbot.net;
import cbot.http.message;
import cbot.http.client;
import cbot.testing;

using namespace cbot::net;
using namespace cbot::http;

int main() {
  event_loop loop;
  client c;
  auto r = loop.run(c.send(parse_origin("https://api.telegram.org"), request{"GET", "/", {}, ""}));
  expect(r.status > 0, std::format("telegram_root: status {}", r.status));
  return finish();
}
