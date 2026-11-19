export module cbot.testing.tg;
import std;
import cbot.error;
import cbot.core;
import cbot.http.message;
import cbot.tg.api;

export namespace cbot::testing {

// Transport that records every request and answers from a queue (JSON bodies, status 200).
// A queued "!neterror" throws net_error instead, as a dropped connection would.
struct fake_transport {
  std::vector<http::request> requests;
  std::deque<std::string> replies;

  tg::transport make() {
    return [this](http::request r) -> cbot::task<http::response> {
      requests.push_back(std::move(r));
      if (replies.empty()) co_return http::response{500, "No reply queued", {}, ""};
      auto body = std::move(replies.front());
      replies.pop_front();
      if (body == "!neterror") throw net_error("fake drop", std::make_error_code(std::errc::connection_reset));
      co_return http::response{200, "OK", {}, std::move(body)};
    };
  }
};

}  // namespace cbot::testing
