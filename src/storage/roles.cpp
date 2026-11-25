module cbot.storage.roles;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.records;

namespace cbot::storage {

namespace {

struct entry {
  std::type_index type;
  detail::holder_factory open;
};
struct registry {
  std::mutex m;
  std::map<std::string, entry> schemes;
};

// The table itself; registering does not load the built-ins (they register through here).
registry& table() {
  static registry r;
  return r;
}
// The table with the built-in providers in it: what every lookup uses.
registry& reg() {
  static std::once_flag builtins;
  std::call_once(builtins, [] { detail::register_builtin_providers(); });
  return table();
}

}  // namespace

void detail::register_factory(std::string scheme, std::type_index type, holder_factory f) {
  auto& r = table();
  std::lock_guard lock(r.m);
  auto [it, added] = r.schemes.try_emplace(std::move(scheme), entry{type, f});
  if (!added && it->second.type != type)
    throw std::logic_error(std::format("storage scheme \"{}\" is registered for another provider type", it->first));
}

std::vector<std::string> provider_schemes() {
  auto& r = reg();
  std::lock_guard lock(r.m);
  std::vector<std::string> out;
  for (auto& [name, e] : r.schemes) out.push_back(name);
  return out;
}

task<role_handle> open_role(std::string_view url_text) {
  auto u = parse_url(url_text);
  std::size_t pool = 1;
  if (auto it = u.query.find("pool"); it != u.query.end()) {
    auto& v = it->second;
    auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), pool);
    if (ec != std::errc() || p != v.data() + v.size() || pool == 0 || pool > 256)
      throw config_error("storage URL: pool must be 1..256");
  }
  detail::holder_factory f = nullptr;
  {
    auto& r = reg();
    std::lock_guard lock(r.m);
    if (auto it = r.schemes.find(u.scheme); it != r.schemes.end()) f = it->second.open;
  }
  if (!f) {
    std::string list;
    for (auto& s : provider_schemes()) list += list.empty() ? s : ", " + s;
    throw config_error(std::format("storage \"{}\" is not available ({})", u.scheme, list));
  }
  auto h = co_await f(u, pool);
  co_return role_handle(u.scheme, std::move(h));
}

task<any_records*> role_handle::records(space_spec s) {
  if (auto it = spaces_.find(s.name); it != spaces_.end()) co_return it->second.get();
  auto name = s.name;
  auto r = std::make_unique<any_records>(co_await h_->open_space(std::move(s)));
  auto [it, added] = spaces_.try_emplace(std::move(name), std::move(r));  // a concurrent open of the same name keeps the first
  co_return it->second.get();
}

}  // namespace cbot::storage
