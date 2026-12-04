// Annotations for button data (spec part D) and other user structs (command arguments, config):
//   struct open_book { [[=cbot::range(1, 1'000'000)]] std::int32_t book; [[=cbot::max_len(20)]] std::string q; };
//   struct [[=cbot::button_id(7), =cbot::signed_button{}]] approve { std::int64_t review; };
export module cbot.button.annotations;
import std;

export namespace cbot {

// An integer field (or the integers inside an optional/array field) takes values lo..hi.
struct range {
  std::int64_t lo, hi;
};

// A config field that must be given (in the file or by CBOT__... in the environment).
struct required_t {};
inline constexpr required_t required{};

// A config field holding a secret: "@file:<path>" reads the value from that file (without its
// trailing newline), and no error or log line shows the value.
struct secret_t {};
inline constexpr secret_t secret{};

// Annotation strings point to arrays made by std::define_static_string: an annotation's value must
// be a constant whose pointers lead to static storage (a pointer to a string literal is rejected).
struct module_t {
  const char* name;
};
// [[=cbot::module("name")]] on a class: a bot module (spec part C). 1..32 characters of [a-z0-9_],
// unique in the app.
consteval module_t module(std::string_view name) { return {std::define_static_string(name)}; }

// A field of a command's argument struct: its line in the usage text and in /help <command>.
struct help_t {
  const char* text;
};
consteval help_t help(std::string_view text) { return {std::define_static_string(text)}; }

// A std::string field holds at most n bytes.
struct max_len {
  std::size_t n;
};

// A button type's id (1..65535) instead of the hash of its name: saves nothing, but survives a
// rename and settles a clash of two hashed names.
struct button_id {
  std::uint16_t id;
};

// The button carries a 32-bit HMAC of its data (config button_secret): forged data is rejected.
struct signed_button {};

// The data must fit in callback_data: never stored on the server (spec D.5).
struct inline_only {};

}  // namespace cbot
