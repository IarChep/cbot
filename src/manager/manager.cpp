module cbot.manager;
import std;
import cbot.core;
import cbot.storage.database;

namespace cbot {

namespace {
thread_local manager_set* t_current = nullptr;
}  // namespace

manager_set::manager_set(storage::shard_storage& st) : st_(&st) { t_current = this; }
manager_set::~manager_set() {
  if (t_current == this) t_current = nullptr;
}
manager_set* manager_set::current() noexcept { return t_current; }

task<void> manager_set::close() {
  for (auto& [type, m] : made_) co_await m->close();
}

}  // namespace cbot
