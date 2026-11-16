module cbot.testing.bot;
import std;
import cbot.json;
import cbot.net;
import cbot.http.message;
import cbot.tg.api;
import cbot.storage.database;
import cbot.storage.open;
import cbot.bot.context;
import cbot.bot.router;
import cbot.bot.dispatcher;

namespace cbot::testing {

struct fake_bot::impl {
  net::event_loop loop;  // first: everything below may need event_loop::current()
  std::deque<std::string> replies;
  std::vector<sent> log;
  std::string lang = "en";
  std::int64_t next_id = 1;
  tg::api api;
  std::optional<storage::database> db;
  i18n texts;
  jobs_t jobs;
  services env;
  router routes;
  dispatcher disp;

  impl()
      : api("TEST", [this](http::request r) -> net::task<http::response> { co_return respond(std::move(r)); }),
        db(loop.run(storage::open_storage("memory"))),
        env{.api = api, .db = &*db, .texts = &texts, .jobs = &jobs},
        disp(routes, env) {
    api.limits.enabled = false;  // tests send faster than Telegram allows
  }

  http::response respond(http::request r) {
    auto method = r.target.substr(r.target.rfind('/') + 1);
    log.push_back({method, r.body});
    std::string result;
    if (!replies.empty()) {
      result = std::move(replies.front());
      replies.pop_front();
    } else {
      result = default_result(method, r.body);
    }
    return http::response{200, "OK", {}, std::format(R"({{"ok":true,"result":{}}})", result)};
  }

  std::string default_result(std::string_view method, std::string_view body) {
    if (method == "getMe") return R"({"id":42,"is_bot":true,"first_name":"bot","username":"test_bot"})";
    bool returns_message = method.starts_with("send") || method.starts_with("copy") ||
                           method.starts_with("forward") || method.starts_with("edit");
    if (!returns_message) return "true";
    std::string chat = body.starts_with('{') ? json::extract(body, "chat_id") : std::string();
    if (chat.empty() || chat.starts_with('"')) chat = "1";
    return std::format(R"({{"message_id":{},"date":0,"chat":{{"id":{},"type":"private"}}}})", next_id++, chat);
  }

  std::string user_json(std::int64_t user) const {
    return std::format(R"({{"id":{},"is_bot":false,"first_name":"User{}","language_code":{}}})", user, user,
                       json::serialize(lang));
  }
  static std::string chat_json(std::int64_t chat) {
    return chat < 0 ? std::format(R"({{"id":{},"type":"supergroup","title":"group"}})", chat)
                    : std::format(R"({{"id":{},"type":"private"}})", chat);
  }

  void push_json(const std::string& json) {
    auto u = json::parse<tg::update>(json);
    if (!u) throw std::invalid_argument("fake_bot: bad update JSON: " + u.error());
    disp.push(std::move(*u), json);
  }

  std::vector<sent> settle() {
    if (!loop.run(disp.idle(std::chrono::seconds(10))))
      throw std::logic_error("fake_bot: handlers still running after 10 s");
    return std::exchange(log, {});
  }
};

fake_bot::fake_bot() : p_(std::make_unique<impl>()) {}
fake_bot::~fake_bot() = default;

cbot::router& fake_bot::routes() { return p_->routes; }
cbot::services& fake_bot::env() { return p_->env; }
storage::database& fake_bot::db() { return *p_->db; }
cbot::dispatcher& fake_bot::dispatch() { return p_->disp; }
net::event_loop& fake_bot::loop() { return p_->loop; }
void fake_bot::language(std::string code) { p_->lang = std::move(code); }
void fake_bot::reply_with(std::string result_json) { p_->replies.push_back(std::move(result_json)); }

void fake_bot::push_text(std::string text, std::int64_t chat, std::int64_t user) {
  auto id = p_->next_id++;
  p_->push_json(std::format(R"({{"update_id":{},"message":{{"message_id":{},"date":0,"chat":{},"from":{},"text":{}}}}})",
                            id, id, impl::chat_json(chat), p_->user_json(user), json::serialize(text)));
}

std::vector<sent> fake_bot::settle() { return p_->settle(); }

std::vector<sent> fake_bot::text(std::string text, std::int64_t chat, std::int64_t user) {
  p_->log.clear();
  push_text(std::move(text), chat, user);
  return settle();
}

std::vector<sent> fake_bot::press(std::string callback_data, std::int64_t chat, std::int64_t user) {
  p_->log.clear();
  auto id = p_->next_id++;
  p_->push_json(std::format(
      R"({{"update_id":{},"callback_query":{{"id":"cb{}","from":{},"chat_instance":"ci","data":{},)"
      R"("message":{{"message_id":{},"date":0,"chat":{},"from":{{"id":42,"is_bot":true,"first_name":"bot"}},"text":"buttons"}}}}}})",
      id, id, p_->user_json(user), json::serialize(callback_data), id, impl::chat_json(chat)));
  return settle();
}

std::vector<sent> fake_bot::feed_json(std::string update_json) {
  p_->log.clear();
  p_->push_json(update_json);
  return settle();
}

std::vector<sent> fake_bot::feed(tg::update u) {
  p_->log.clear();
  p_->disp.push(std::move(u), "{}");
  return settle();
}

}  // namespace cbot::testing
