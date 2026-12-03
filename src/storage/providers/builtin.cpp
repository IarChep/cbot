// The built-in providers: the only place that knows them (spec 1). They are registered exactly as
// a user's provider is (register_provider<P>), when the registry is first used.
module cbot.storage.roles;
import std;
import cbot.storage;
import cbot.storage.providers.memory;
import cbot.storage.providers.redis;
import cbot.storage.providers.tiered;
#ifdef CBOT_WITH_SQLITE
import cbot.storage.providers.sqlite;
#endif
#ifdef CBOT_WITH_POSTGRES
import cbot.storage.providers.postgres;
#endif
#ifdef CBOT_WITH_MYSQL
import cbot.storage.providers.mysql;
#endif

namespace cbot::storage::detail {

void register_builtin_providers() {
  register_provider<memory_provider>("memory");
  register_provider<redis_provider>("redis");
  register_provider<tiered_provider>("tiered");
#ifdef CBOT_WITH_SQLITE
  register_provider<sqlite_provider>("sqlite");
#endif
#ifdef CBOT_WITH_POSTGRES
  register_provider<postgres_provider>("postgres");
  register_provider<postgres_provider>("postgresql");
#endif
#ifdef CBOT_WITH_MYSQL
  register_provider<mysql_provider>("mysql");
  register_provider<mysql_provider>("mariadb");
#endif
}

}  // namespace cbot::storage::detail
