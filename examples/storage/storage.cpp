module examples.storage;
import std;
import cbot;

namespace examples::storage {

cbot::task<std::string> storage::city(cbot::context& c, std::optional<std::string> name) {
  if (name) {
    co_await c.set_user_data(prefs{*name});
    co_return std::format("Saved: {}", *name);
  }
  auto p = co_await c.user_data<prefs>();  // T{} when nothing is stored
  co_return p.city.empty() ? "No city yet: /city Paris" : std::format("Your city: {}", p.city);
}

cbot::task<std::string> storage::note(cbot::context& c, std::string text) {
  auto& m = c.manager<notebook>();
  auto id = c.user().id;
  (void)co_await m.insert(notebook{.user = id});  // false when it exists already: update() needs one
  std::size_t count = 0;
  // update() runs the function on a copy in this entity's turn; storage gets the copy, then the cache:
  // if the function throws or the write fails, neither changes.
  co_await m.update(id, [&](notebook& n) {
    n.notes.push_back(text);
    count = n.notes.size();
  });
  co_return std::format("Saved ({} notes)", count);
}

cbot::task<std::string> storage::notes(cbot::context& c) {
  auto n = co_await c.manager<notebook>().get(c.user().id);  // a copy; a cache hit needs no I/O
  if (!n || n->notes.empty()) co_return "No notes yet";
  std::string out;
  for (std::size_t i = 0; i < n->notes.size(); ++i) out += std::format("{}. {}\n", i + 1, n->notes[i]);
  co_return out;
}

}  // namespace examples::storage
