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
  // Special members live in api.cpp: a bot module holding a sent_message never compiles tg::message's.
  sent_message(api& a, message m);
  sent_message(api& a, std::string inline_message_id);
  sent_message(api& a, std::int64_t chat_id, std::int64_t message_id);  // a copy: no Message known
  sent_message(const sent_message&);
  sent_message(sent_message&&) noexcept;
  sent_message& operator=(const sent_message&);
  sent_message& operator=(sent_message&&) noexcept;
  ~sent_message();

  // Latest known state (refreshed by edits that return the message); nullptr for inline messages.
  const message* msg() const noexcept { return msg_.get(); }
  const message& operator*() const;  // std::logic_error for inline messages
  const message* operator->() const { return &**this; }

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
  std::shared_ptr<const message> msg_;
};

}  // namespace cbot::tg
