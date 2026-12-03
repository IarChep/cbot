module cbot.storage.collection;
import std;
import cbot.storage;

namespace cbot::storage::coll {

namespace {
struct impl_registry {
  std::mutex m;
  std::map<std::string, impl_entry> impls;
};
impl_registry& impls() {
  static impl_registry r;
  return r;
}
}  // namespace

void register_impl(std::string name, impl_entry e) {
  auto& r = impls();
  std::lock_guard lock(r.m);
  auto [it, added] = r.impls.try_emplace(std::move(name), e);
  if (!added && it->second.make != e.make)
    throw std::logic_error(std::format("collection \"{}\" has two collection_impl types", it->first));
}

std::optional<impl_entry> find_impl(const std::string& name) {
  auto& r = impls();
  std::lock_guard lock(r.m);
  if (auto it = r.impls.find(name); it != r.impls.end()) return it->second;
  return std::nullopt;
}

}  // namespace cbot::storage::coll
