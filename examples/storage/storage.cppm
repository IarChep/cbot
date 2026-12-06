// Storage: per-user data with no schema, and an entity kept by a manager.
export module examples.storage;
import std;
import cbot;

export namespace examples::storage {

// Per-user data: any serializable struct, stored under (its type, the user). No table to declare.
struct prefs {
  std::string city;
};

// An entity: a type with a key, stored in the collection "notes". Its manager keeps a cache; each key
// has an owner shard, and the changes to one entity run one at a time (different ones in parallel).
struct [[=cbot::entity("notes")]] notebook {
  [[=cbot::key]] std::int64_t user = 0;
  std::vector<std::string> notes;
};

struct [[=cbot::module("storage")]] storage {
  [[=cbot::on::command("city", "Your city: /city Paris, or /city to see it")]]
  cbot::task<std::string> city(cbot::context& c, std::optional<std::string> name);
  [[=cbot::on::command("note", "Save a note: /note buy tea")]] cbot::task<std::string> note(cbot::context& c, std::string text);
  [[=cbot::on::command("notes", "Your notes")]] cbot::task<std::string> notes(cbot::context& c);
};

}  // namespace examples::storage
