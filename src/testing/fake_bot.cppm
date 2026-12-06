// A bot without Telegram, for tests: feed it text or button presses, get back what it sent. Tests of
// modules use cbot::testing::harness<^^ns>, which runs them on this:
//   testing::fake_bot b({.modules = &modules::tables<^^ns>::rules});
//   auto sent = b.text("/ping");   // sent[0].method == "sendMessage", sent[0].json contains "pong"
// With threads > 1 (CBOT_TEST_THREADS=4 runs a test's *_n4 twin) updates go through real shards on
// background threads; run(), configure(), in_flight() and shutdown() work for any thread count.
export module cbot.testing.bot;
import std;
import cbot.core;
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

// The callback_data of every inline button in a sent message's keyboard, row by row.
std::vector<std::string> callback_data(const sent& s);
// (text, callback_data) of every inline button with data, row by row.
std::vector<std::pair<std::string, std::string>> buttons(const sent& s);

// CBOT_TEST_THREADS, or 1.
std::size_t test_threads();

struct fake_bot_options {
  std::size_t threads = test_threads();
  std::chrono::seconds dialog_timeout{600};  // ask(), and the FSM's TTL (fixed when storage opens, as in cbot::bot)
  // The default and persistent roles ("cache" is "memory"). A file ("sqlite:/tmp/x.db") outlives the
  // fake_bot: a second one on it sees what the first left, as a restarted bot does.
  std::string storage = "memory";
  const module_rules* modules = nullptr;  // the static rules of the modules the updates go to
  std::string help_command = {};          // "help": the library's /help, as cbot::bot adds from its config
  std::string bot_username = {};          // "/cmd@other" is not this bot's command when set
};

// Rule selection + services over a fake Bot API transport and in-memory storage. One thread: its own event
// loop on the calling thread (a test using it creates no other loop). More: shards on background
// threads, chats pinned by key as in cbot::bot. Every feeding call waits until all handlers finished.
class fake_bot {
 public:
  explicit fake_bot(fake_bot_options o = {});
  ~fake_bot();
  fake_bot(const fake_bot&) = delete;
  fake_bot& operator=(const fake_bot&) = delete;

  std::size_t threads() const noexcept;
  // setMyCommands as cbot::bot sends it at start, without the commands of modules switched off in
  // `shard_modules` (shard 0's); returns what was sent.
  std::vector<sent> publish_commands(void* shard_modules = nullptr);
  // Shard 0's services and storage (the only ones with one thread); configure() changes all.
  cbot::services& env();
  storage::database& db();
  cbot::bot_data& data();             // the library's collections (fsm, user_data, buttons, jobs, ...)
  storage::shard_storage& storage();  // every role
  void configure(std::function<void(cbot::services&)> f);
  // Runs f(i, services) on every shard i, in its thread, and waits for all (module sets: made,
  // started and stopped where they live).
  void on_each_shard(std::function<task<void>(std::size_t, cbot::services&)> f);
  // One thread only.
  cbot::dispatcher& dispatch();
  event_loop& loop();

  // Runs `t` on shard 0 and returns its result.
  template <class T>
  T run(task<T> t);
  // bot.run(cbot::sleep(5ms)): an awaiter, as a task.
  template <cbot::awaitable A>
  cbot::await_result_t<A> run(A a) {
    return run(cbot::detail::as_task(std::move(a)));
  }
  std::size_t in_flight();  // updates queued or being handled, all shards
  void shutdown();          // every shard's dispatcher: no more updates, parked dialogs cancelled
  std::uint64_t dropped_updates() const noexcept;  // repeated update ids dropped, as cbot::bot does
  // What cbot::bot does at start: on_dialog_interrupted for every dialog mark in storage (left by a
  // fake_bot that stopped while a handler waited in ask()); returns what the hooks sent.
  std::vector<sent> interrupted_dialogs();

  // The user's language_code in fed updates.
  void language(std::string code);
  // Queues the "result" of the next Bot API call; by default a call gets a minimal Message
  // (send*, copy*, forward*, edit*), the bot's user (getMe) or true.
  void reply_with(std::string result_json);

  std::vector<sent> text(std::string text, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> press(std::string callback_data, std::int64_t chat = 1, std::int64_t user = 1);
  // A message with a document (message.document: file_id, file_name).
  std::vector<sent> document(std::string file_id, std::string file_name, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> feed_json(std::string update_json);  // a whole update as Telegram sends it
  std::vector<sent> feed(tg::update u);

  // Without waiting: queue several updates, then settle() runs them all.
  void push_text(std::string text, std::int64_t chat = 1, std::int64_t user = 1);
  std::vector<sent> settle();

 private:
  struct impl;
  void run_task(task<void> t);
  std::unique_ptr<impl> p_;
};

template <class T>
task<void> store_into(task<T> t, std::optional<T>& out) {
  out.emplace(co_await std::move(t));
}

template <class T>
T fake_bot::run(task<T> t) {
  if constexpr (std::is_void_v<T>) {
    run_task(std::move(t));
  } else {
    std::optional<T> out;
    run_task(store_into(std::move(t), out));
    return std::move(*out);
  }
}

}  // namespace cbot::testing
