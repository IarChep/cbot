module cbot.storage.database;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;
import cbot.storage.sql;
import cbot.storage.records;
import cbot.storage.sql_records;
import cbot.storage.roles;
import cbot.storage.collection;

// Out of the interface: GCC 16 cannot read back module interfaces that define non-inline coroutines.
namespace cbot::storage {

void check_placeholders(std::string_view sql, std::size_t args) {
  auto n = count_placeholders(sql);
  if (n != args)
    throw storage_error(storage_errc::invalid, std::format("SQL has {} placeholder(s), {} argument(s) given: {}", n, args, sql));
}

// ---- database ----

database::database(database& outer, sql_tx& tx)
    : role_(outer.role_), sql_(outer.sql_), tx_(&tx), kv_(nullptr), kv_space_(outer.kv_space_), kv_table_(outer.kv_table_) {
  if (!kv_table_) return;  // the role's KV is not SQL: refused inside (no_kv)
  tx_engine_ = std::make_unique<tx_engine>(tx);
  tx_kv_ = std::make_unique<any_records>(make_any_records_of(sql_space<tx_engine>(*tx_engine_, kv_table_), outer.kv_->caps()));
  kv_ = tx_kv_.get();
}

void database::no_kv() {
  throw storage_error(storage_errc::unsupported,
                      "db.tx: this role's KV is not in its SQL database (its provider keeps records of its own); "
                      "write it outside the transaction");
}

any_sql& database::sql() {
  if (!sql_) throw storage_error(storage_errc::unsupported, std::format("storage {}: no SQL", role_->scheme()));
  return *sql_;
}

task<sql_result> database::run(std::string sql, std::vector<sql_value> params) {
  if (tx_) co_return co_await tx_->query(std::move(sql), std::move(params));
  co_return co_await this->sql().query(std::move(sql), std::move(params));
}

task<void> database::tx(std::move_only_function<task<void>(database&)> body) {
  if (tx_) throw storage_error(storage_errc::invalid, "db.tx: nested transactions are not supported");
  co_await sql().transaction([this, &body](sql_tx& t) -> task<void> {
    database view(*this, t);
    co_await body(view);
  });
}

task<independent_results> database::pipeline(batch_mode mode, std::vector<sql_statement> statements) {
  if (mode == batch_mode::independent) {
    if (tx_)
      throw storage_error(storage_errc::invalid,
                          "db.pipeline(independent) inside db.tx: a failed statement ends the transaction; use atomic");
    co_return co_await sql().pipeline_independent(std::move(statements));
  }
  std::vector<sql_result> rs;
  if (tx_)
    rs = co_await run_statements(*tx_, std::move(statements));
  else
    rs = co_await sql().pipeline(std::move(statements));
  independent_results out;
  out.reserve(rs.size());
  for (auto& r : rs) out.emplace_back(std::move(r));
  co_return out;
}

task<void> database::migrate(std::vector<std::string> steps) {
  if (tx_) throw storage_error(storage_errc::invalid, "db.migrate inside db.tx");
  auto& s = sql();
  using none = std::vector<sql_value>;  // no braced lists here: GCC 16 ICEs on them in looping coroutines
  co_await s.query("CREATE TABLE IF NOT EXISTS cbot_schema(version INTEGER NOT NULL)", none());
  auto r = co_await s.query("SELECT version FROM cbot_schema", none());
  std::int64_t version = r.rows.empty() ? 0 : std::get<std::int64_t>(r.rows[0][0]);
  if (r.rows.empty()) co_await s.query("INSERT INTO cbot_schema(version) VALUES(0)", none());
  if (std::int64_t(steps.size()) < version)
    throw storage_error(storage_errc::invalid,
                        std::format("migrate: the database is at version {} but only {} steps are given "
                                    "(applied steps must never be removed)",
                                    version, steps.size()));
  for (auto i = version; i < std::int64_t(steps.size()); ++i) {
    co_await s.transaction([step = steps[std::size_t(i)], next = i + 1](sql_tx& t) -> task<void> {
      co_await t.query(step, std::vector<sql_value>());
      std::vector<sql_value> v(1, sql_value(next));
      co_await t.query("UPDATE cbot_schema SET version = ?", std::move(v));
    });
  }
}

// ---- shard_storage ----

task<std::unique_ptr<shard_storage>> shard_storage::open(std::map<std::string, std::string> roles,
                                                         std::map<std::string, collection_settings> settings) {
  std::unique_ptr<shard_storage> s(new shard_storage);  // ownership: a private constructor, owned at once
  for (auto& [name, url] : roles) {
    auto it = s->by_url_.find(url);
    if (it == s->by_url_.end()) {
      auto r = co_await open_role(url);
      it = s->by_url_.emplace(url, std::make_unique<role_handle>(std::move(r))).first;
    }
    s->roles_.emplace(name, it->second.get());
  }
  for (auto& [name, r] : s->roles_) {
    auto key = "kv@" + name;
    auto ks = settings.contains(key) ? settings.at(key)
              : name == "default" && settings.contains("kv") ? settings.at("kv")
                                                             : collection_settings{};
    auto mode = ks.schema ? schema_mode_of(*ks.schema, "collections." + key) : schema_mode::create;
    auto space = r->records_over_sql() ? ks.table.value_or("cbot_kv") : ks.prefix.value_or("kv");
    space_spec spec{.name = space, .ttl = true, .schema = mode};  // named: braced temporaries in a looping coroutine ICE
    auto* kv = co_await r->records(std::move(spec));
    std::shared_ptr<const table_statements> st;
    if (r->records_over_sql()) st = std::make_shared<const table_statements>(build_record_statements(r->sql()->dialect(), space));
    s->dbs_.emplace(name, std::make_unique<database>(*r, *kv, space, std::move(st)));
  }
  std::map<std::string, role_handle*> by_name(s->roles_.begin(), s->roles_.end());
  s->cols_ = std::make_unique<collections>(std::move(by_name), std::move(settings));
  co_return s;
}

void shard_storage::unknown(std::string_view role) const {
  std::string names;
  for (auto& [n, r] : roles_) names += (names.empty() ? "" : ", ") + n;
  throw storage_error(storage_errc::invalid, std::format("no storage role '{}' (configured: {})", role, names));
}

database& shard_storage::db(std::string_view role) {
  auto it = dbs_.find(role);
  if (it == dbs_.end()) unknown(role);
  return *it->second;
}

role_handle& shard_storage::role(std::string_view role) {
  auto it = roles_.find(role);
  if (it == roles_.end()) unknown(role);
  return *it->second;
}

}  // namespace cbot::storage
