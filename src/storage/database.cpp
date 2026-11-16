module cbot.storage.database;
import std;
import cbot.error;
import cbot.net;
import cbot.storage;

// Out of the interface: GCC 16 cannot read back module interfaces that define non-inline coroutines.
namespace cbot::storage {

net::task<void> database::tx(std::move_only_function<net::task<void>(database&)> body) {
  co_await sql().transaction([&](sql_database& t) -> net::task<void> {
    // the transaction's view is also a kv_store for cbot's SQL stores; non-owning pointers
    auto* tkv = dynamic_cast<kv_store*>(&t);
    database view(tkv ? std::shared_ptr<kv_store>(std::shared_ptr<kv_store>(), tkv) : kv_,
                  std::shared_ptr<sql_database>(std::shared_ptr<sql_database>(), &t));
    co_await body(view);
  });
}

net::task<void> database::migrate(std::vector<std::string> steps) {
  auto& s = sql();
  using none = std::vector<sql_value>;  // no braced lists here: GCC 16 ICEs on them in looping coroutines
  co_await s.query("CREATE TABLE IF NOT EXISTS cbot_schema(version INTEGER NOT NULL)", none());
  auto r = co_await s.query("SELECT version FROM cbot_schema", none());
  std::int64_t version = r.rows.empty() ? 0 : std::get<std::int64_t>(r.rows[0][0]);
  if (r.rows.empty()) co_await s.query("INSERT INTO cbot_schema(version) VALUES(0)", none());
  if (std::int64_t(steps.size()) < version)
    throw storage_error(std::format("migrate: the database is at version {} but only {} steps are given "
                                    "(applied steps must never be removed)",
                                    version, steps.size()));
  for (auto i = version; i < std::int64_t(steps.size()); ++i) {
    co_await s.transaction([step = steps[std::size_t(i)], next = i + 1](sql_database& t) -> net::task<void> {
      co_await t.query(step, std::vector<sql_value>());
      std::vector<sql_value> v(1, sql_value(next));
      co_await t.query("UPDATE cbot_schema SET version = ?", std::move(v));
    });
  }
}

}  // namespace cbot::storage
