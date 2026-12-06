module examples.showcase;
import std;
import cbot;

namespace examples::showcase {

namespace {

struct item {
  std::string_view title, about, try_it;
};
constexpr std::array<item, 9> items{{
    {"1. Hello", "A module, commands, a reply as a returned string, typed arguments.", "/hello, /add 2 3"},
    {"2. Dialogs", "ask() waits for the user's next message: a dialog is code written top to bottom.", "/signup"},
    {"3. Buttons", "A button's data is a struct, routed by its type; signed buttons cannot be forged.", "/counter"},
    {"4. States", "A stored state per user: the flow survives a restart of the bot.", "/order"},
    {"5. Storage", "Per-user data, and an entity changed through its manager.", "/city Paris, /note tea, /notes"},
    {"6. Jobs", "Work scheduled for later, stored until it runs.", "/remind 1 tea"},
    {"7. Services", "One shared object for the whole bot, background work, calls across shards.", "/visit, /stats"},
    {"8. Guards", "Guards, middleware and error handlers around a module's handlers.", "/admin, /boom"},
    {"9. Texts", "Module texts, checked against their arguments at compile time.", "/greet"},
}};

constexpr std::string_view menu_text = "cbot examples: pick a feature";

cbot::tg::keyboard menu_keys() {
  cbot::tg::keyboard kb;
  for (std::uint8_t n = 1; n <= items.size(); ++n) {
    kb.button(std::string(items[n - 1].title), topic{n});
    if (n % 3 == 0) kb.row();
  }
  return kb;
}

}  // namespace

cbot::task<> showcase::start(cbot::context& c) { co_await c.reply(std::string(menu_text), menu_keys()); }

cbot::task<> showcase::open(cbot::context& c, topic t) {
  auto& it = items.at(t.n - 1);
  co_await c.edit(std::format("{}\n{}\nTry: {}", it.title, it.about, it.try_it), cbot::tg::keyboard{}.button("Back", back{}));
}

cbot::task<> showcase::menu(cbot::context& c, back) { co_await c.edit(std::string(menu_text), menu_keys()); }

}  // namespace examples::showcase
