// A bot without Telegram, for tests: feed it text or button presses, get back what it sent.
//   testing::fake_bot b;
//   b.routes().command("ping", [](context&) { return "pong"; });
//   auto sent = b.text("/ping");   // sent[0].method == "sendMessage", sent[0].json contains "pong"
export module cbot.testing.bot;
import std;
import cbot.net;
import cbot.tg.api;
import cbot.storage.database;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.dispatcher;

export namespace cbot::testing {

struct sent {
  std::string method;  // "sendMessage"
  std::string json;    // the request body
};

// Router + services over a fake Bot API transport and in-memory storage, with its own event loop
// (so a test using it creates no other loop). Every call runs the loop until all handlers finished.
class fake_bot {
 public:
  fake_bot();
  ~fake_bot();
  fake_bot(const fake_bot&) = delete;
  fake_bot& operator=(const fake_bot&) = delete;

  cbot::router& routes();
  cbot::services& env();
  storage::database& db();
  cbot::dispatcher& dispatch();
  net::event_loop& loop();

  // The user's language_code in fed updates.
  void language(std::string code);
  // Queues the "result" of the next Bot API call; by default a call gets a minimal Message
  // (send*, copy*, forward*, edit*), the bot's user (getMe) or true.
  void reply_with(std::string result_json);

  std::vector<sent> text(std::string text, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> press(std::string callback_data, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> feed_json(std::string update_json);  // a whole update as Telegram sends it
  std::vector<sent> feed(tg::update u);

  // Without waiting: queue several updates, then settle() runs them all.
  void push_text(std::string text, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> settle();

 private:
  struct impl;
  std::unique_ptr<impl> p_;
};

}  // namespace cbot::testing
