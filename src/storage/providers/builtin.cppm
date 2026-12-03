// The built-in providers as a type list: the one place that names them (spec 1). Their registration
// (builtin.cpp) and the closed set context::with_db instantiates its block for come from it. tiered
// is not in it: it opens its record spaces asynchronously, so it has no static binding (with_db
// gives it the config facade).
export module cbot.storage.providers.builtin;
import std;
export import cbot.storage.providers.memory;
export import cbot.storage.providers.redis;
#ifdef CBOT_WITH_SQLITE
export import cbot.storage.providers.sqlite;
#endif
#ifdef CBOT_WITH_POSTGRES
export import cbot.storage.providers.postgres;
#endif
#ifdef CBOT_WITH_MYSQL
export import cbot.storage.providers.mysql;
#endif

export namespace cbot::storage {

template <class... P>
struct type_list {};

using builtin_providers = type_list<memory_provider, redis_provider
#ifdef CBOT_WITH_SQLITE
                                    , sqlite_provider
#endif
#ifdef CBOT_WITH_POSTGRES
                                    , postgres_provider
#endif
#ifdef CBOT_WITH_MYSQL
                                    , mysql_provider
#endif
                                    >;

}  // namespace cbot::storage
