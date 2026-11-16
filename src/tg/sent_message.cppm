export module cbot.tg.api:sent_message;
import std;
import cbot.net;
import cbot.tg.methods;

export namespace cbot::tg {

class api;  // defined in :core (same module)

// A message the bot sent (or an inline message it can edit). Edits of any kind; an edit that
// changes nothing ("message is not modified") is not an error.
class sent_message {
 public:
  sent_message(api& a, message m) : api_(&a), target_(chat_target{m.chat.id, m.message_id}), msg_(std::move(m)) {}
  sent_message(api& a, std::string inline_message_id) : api_(&a), target_(std::move(inline_message_id)) {}

  // Latest known state (refreshed by edits that return the message; empty for inline messages).
  const std::optional<message>& msg() const noexcept { return msg_; }

  net::task<void> edit_text(std::string text, std::optional<inline_keyboard_markup> keyboard = {});
  net::task<void> edit_caption(std::string caption, std::optional<inline_keyboard_markup> keyboard = {});
  net::task<void> edit_media(input_media media, std::optional<inline_keyboard_markup> keyboard = {});
  net::task<void> edit_keyboard(inline_keyboard_markup keyboard);
  net::task<void> remove();  // chat messages only

 private:
  struct chat_target {
    std::int64_t chat_id;
    std::int64_t message_id;
  };

  template <class P>
  P targeted() const;
  template <class P>
  net::task<void> edit(P params);

  api* api_;
  std::variant<chat_target, std::string> target_;
  std::optional<message> msg_;
};

}  // namespace cbot::tg
