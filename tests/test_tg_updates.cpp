import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.http.message;
import cbot.tg.api;
import cbot.tg.updates;
import cbot.testing;
import cbot.testing.tg;

using namespace cbot;
using namespace std::chrono_literals;

std::string upd(int id) {
  return std::format(R"({{"update_id":{},"message":{{"message_id":1,"date":1,"chat":{{"id":5,"type":"private"}},"text":"t{}"}}}})", id, id);
}

cbot::task<int> post(std::uint16_t port, std::string method, std::string secret, std::string body) {
  auto s = co_await net::tcp_socket::connect("127.0.0.1", port);
  std::string req = std::format("{} /hook HTTP/1.1\r\nHost: x\r\nContent-Length: {}\r\n", method, body.size());
  if (!secret.empty()) req += std::format("X-Telegram-Bot-Api-Secret-Token: {}\r\n", secret);
  req += "\r\n" + body;
  co_await s.write_all(req);
  std::string buf;
  std::array<char, 4096> tmp;
  http::response r;
  for (;;) {
    if (http::parse_response(buf, r, 1 << 20)) co_return r.status;
    auto n = co_await s.read(tmp);
    if (n == 0) co_return 0;
    buf.append(tmp.data(), n);
  }
}

int main() {
  cbot::event_loop loop;
  constexpr std::string_view ok_true = R"({"ok":true,"result":true})";
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_true);
    ft.replies.push_back(std::format(R"({{"ok":true,"result":[{},{}]}})", upd(10), upd(11)));
    ft.replies.push_back(std::format(R"({{"ok":true,"result":[{}]}})", upd(12)));
    tg::api api("T", ft.make());
    std::vector<std::int64_t> seen;
    std::string raw12;
    std::stop_source stop;
    loop.run(tg::run_polling(
        api,
        [&](tg::update u, std::string raw) {
          seen.push_back(u.update_id);
          if (u.update_id == 12) {
            raw12 = raw;
            stop.request_stop();
          }
        },
        {.stop = stop.get_token()}));
    expect(ft.requests.size() == 3, "polling: stop ends the loop after the batch (no further requests)");
    expect(ft.requests.at(0).target == "/botT/deleteWebhook", "polling: deleteWebhook first");
    expect(seen == std::vector<std::int64_t>{10, 11, 12}, "polling_offsets: all delivered");
    expect(!ft.requests.at(1).body.contains("offset"), "polling_offsets: no offset at start");
    expect(ft.requests.at(2).body.contains(R"("offset":12)"), std::format("polling_offsets: {}", ft.requests.at(2).body));
    expect(raw12.contains(R"("text":"t12")"), "polling: raw JSON handed over");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_true);
    ft.replies.emplace_back("!neterror");
    ft.replies.push_back(std::format(R"({{"ok":true,"result":[{}]}})", upd(5)));
    tg::api api("T", ft.make());
    std::int64_t got = 0;
    std::stop_source stop;
    loop.run(tg::run_polling(
        api,
        [&](tg::update u, std::string) {
          got = u.update_id;
          stop.request_stop();
        },
        {.timeout_s = 30, .backoff = 10ms, .stop = stop.get_token()}));
    expect(got == 5, "polling_survives_transport_error");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(R"({"ok":false,"error_code":401,"description":"Unauthorized"})");
    tg::api api("T", ft.make());
    expect_throws<api_error>([&] { loop.run(tg::run_polling(api, [](tg::update, std::string) {})); },
                             "polling_bad_token");
  }
  {
    testing::fake_transport ft;
    ft.replies.emplace_back(ok_true);
    tg::api api("T", ft.make());
    std::vector<std::int64_t> seen;
    tg::webhook_receiver recv(api, {.url = "https://example.org/hook", .listen_port = 0, .secret = "s3cret"},
                              [&](tg::update u, std::string) { seen.push_back(u.update_id); });
    cbot::spawn(recv.run());
    auto port = recv.port();
    expect(loop.run(post(port, "POST", "s3cret", upd(1))) == 200, "webhook_ok: 200");
    expect(seen == std::vector<std::int64_t>{1}, "webhook_ok: delivered");
    auto& set = ft.requests.at(0);
    expect(set.target == "/botT/setWebhook" && set.body.contains(R"("url":"https://example.org/hook")") &&
               set.body.contains(R"("secret_token":"s3cret")"),
           std::format("webhook_ok: setWebhook {}", set.body));
    expect(loop.run(post(port, "POST", "wrong", upd(2))) == 401, "webhook_bad_secret: 401");
    expect(loop.run(post(port, "POST", "", upd(3))) == 401, "webhook_bad_secret: missing header 401");
    expect(seen.size() == 1, "webhook_bad_secret: not delivered");
    expect(loop.run(post(port, "GET", "s3cret", "")) == 405, "webhook_method: 405");
    expect(loop.run(post(port, "POST", "s3cret", "not json")) == 400, "webhook_body: 400");
  }
  {
    testing::fake_transport ft;
    tg::api api("T", ft.make());
    tg::webhook_receiver recv(api, {.url = "https://e/h", .listen_port = 0}, [](tg::update, std::string) {});
    expect(recv.secret().size() == 32, "generated secret length");
  }
  return finish();
}
