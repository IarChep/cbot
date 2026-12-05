module cbot.storage.sql_records;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;

namespace cbot::storage {

std::int64_t unix_ms_now() noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool integer_text(std::string_view v) noexcept {
  std::int64_t n = 0;
  auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
  return ec == std::errc() && p == v.data() + v.size() && !v.empty();
}

namespace {
std::atomic<std::uint32_t> next_id{1u << 20};  // statement ids of record spaces (16 per space)

std::string replace_all(std::string s, std::string_view from, std::string_view to, int* count = nullptr) {
  for (auto pos = s.find(from); pos != s.npos; pos = s.find(from, pos + to.size())) {
    s.replace(pos, from.size(), to);
    if (count) ++*count;
  }
  return s;
}
}  // namespace

namespace {
bool plain_name(std::string_view n) {
  return !n.empty() && std::ranges::all_of(n, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}
}  // namespace

table_statements build_table_statements(const sql_dialect& d, std::string_view table, std::string_view key_column,
                                        std::string_view key_type, std::span<const column_def> values) {
  if (!plain_name(table)) throw storage_error(storage_errc::invalid, std::format("storage: bad table name '{}'", table));
  for (auto& c : values)
    if (!plain_name(c.name)) throw storage_error(storage_errc::invalid, std::format("storage: bad column name '{}'", c.name));
  if (!plain_name(key_column)) throw storage_error(storage_errc::invalid, std::format("storage: bad column name '{}'", key_column));
  auto q = [&](std::string_view id) { return std::format("{0}{1}{0}", d.quote, id); };
  const auto t = q(table), k = q(key_column), e = q("expires_at"), ver = q("version");
  const auto live = std::format("({0} IS NULL OR {0} > ?)", e);
  std::vector<std::string> vs;
  for (auto& c : values) vs.push_back(q(c.name));
  auto join = [](const std::vector<std::string>& parts, auto f) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? ", " : "") + f(parts[i]);
    return out;
  };
  auto same = [](const std::string& s) { return s; };
  table_statements s;
  s.table = std::string(table);
  s.columns.push_back({std::string(key_column), std::string(key_type), false, true});
  for (auto& c : values) s.columns.push_back(c);
  s.columns.push_back({"expires_at", std::string(d.int_type), true, false});
  s.columns.push_back({"version", std::string(d.int_type), false, false});
  s.returning = d.returning;
  s.duplicate_key = d.upsert == sql_dialect::upsert_style::on_duplicate_key;
  s.values = values.size();
  s.text_key = key_type != d.int_type;
  s.id = next_id.fetch_add(16);
  std::string cols = std::format("{} {} PRIMARY KEY", k, key_type);
  for (std::size_t i = 0; i < values.size(); ++i)
    cols += std::format(", {} {}{}", vs[i], values[i].type, values[i].nullable ? "" : " NOT NULL");
  s.create_table = std::format("CREATE TABLE IF NOT EXISTS {}({}, {} {}, {} {} NOT NULL)", t, cols, e, d.int_type, ver, d.int_type);
  const auto vlist = join(vs, same);
  s.get = std::format("SELECT {}, {} FROM {} WHERE {} = ? AND {}", vlist, ver, t, k, live);
  std::string marks(values.size() * 3, ' ');
  marks.clear();
  for (std::size_t i = 0; i < values.size(); ++i) marks += ", ?";
  const auto insert = std::format("INSERT INTO {}({}, {}, {}, {}) VALUES(?{}, ?, ?)", t, k, vlist, e, ver, marks);
  if (s.duplicate_key) {  // MySQL / MariaDB: assignments run left to right, so the version goes first
    const auto bump = std::format("IF({0} + 1 > VALUES({0}), {0} + 1, VALUES({0}))", ver);
    s.put = std::format("{} ON DUPLICATE KEY UPDATE {} = {}, {}, {} = VALUES({})", insert, ver, bump,
                        join(vs, [](const std::string& c) { return std::format("{0} = VALUES({0})", c); }), e, e);
    const auto expired = std::format("{0} IS NOT NULL AND {0} <= ?", e);
    s.create = std::format("{} ON DUPLICATE KEY UPDATE {} = IF({}, {}, {}), {}, {} = IF({}, VALUES({}), {})", insert, ver, expired,
                           bump, ver, join(vs, [&](const std::string& c) { return std::format("{0} = IF({1}, VALUES({0}), {0})", c, expired); }),
                           e, expired, e, e);
    s.create_now_args = int(values.size()) + 2;
    if (values.size() == 1)
      s.add = std::format(
          "INSERT INTO {0}({1}, {2}, {3}, {4}) VALUES(?, ?, NULL, ?) ON DUPLICATE KEY UPDATE {4} = {5}, "
          "{2} = CAST(IF({3} IS NOT NULL AND {3} <= ?, 0, CAST({2} AS SIGNED)) + ? AS CHAR), {3} = IF({3} IS NOT NULL AND {3} <= ?, NULL, {3})",
          t, k, vs[0], e, ver, bump);
  } else {  // ON CONFLICT (SQLite, Postgres)
    const auto bump = std::format("CASE WHEN {0}.{1} + 1 > excluded.{1} THEN {0}.{1} + 1 ELSE excluded.{1} END", t, ver);
    const auto ret = d.returning ? std::format(" RETURNING {}", ver) : std::string();
    const auto set_all = join(vs, [](const std::string& c) { return std::format("{0} = excluded.{0}", c); });
    s.put = std::format("{} ON CONFLICT({}) DO UPDATE SET {}, {} = excluded.{}, {} = {}{}", insert, k, set_all, e, e, ver, bump, ret);
    s.create = std::format("{} ON CONFLICT({}) DO UPDATE SET {}, {} = excluded.{}, {} = {} WHERE {}.{} IS NOT NULL AND {}.{} <= ?",
                           insert, k, set_all, e, e, ver, bump, t, e, t, e);
    // An expired value counts as 0 and loses its expiry; a non-integer value matches no row (SQLite
    // casts 'abc' to 0 silently, so the WHERE clause rejects it; Postgres fails the cast: invalid).
    if (values.size() == 1)
      s.add = std::format(
          "INSERT INTO {0}({1}, {2}, {3}, {4}) VALUES(?, ?, NULL, ?) ON CONFLICT({1}) DO UPDATE SET "
          "{2} = CAST(CASE WHEN {0}.{3} <= ? THEN 0 ELSE CAST({0}.{2} AS {6}) END + ? AS {7}), "
          "{3} = CASE WHEN {0}.{3} <= ? THEN NULL ELSE {0}.{3} END, {4} = {5} "
          "WHERE {0}.{3} <= ? OR CAST(CAST({0}.{2} AS {6}) AS {7}) = {0}.{2}{8}",
          t, k, vs[0], e, ver, bump, d.int_type, d.text_type, d.returning ? std::format(" RETURNING {}", vs[0]) : std::string());
  }
  s.replace = std::format("UPDATE {0} SET {1}, {2} = ?, {3} = CASE WHEN {3} + 1 > ? THEN {3} + 1 ELSE ? END WHERE {4} = ? AND {3} = ? AND {5}",
                          t, join(vs, [](const std::string& c) { return c + " = ?"; }), e, ver, k, live);
  s.remove = std::format("DELETE FROM {} WHERE {} = ? AND {}", t, k, live);
  s.remove_version = std::format("DELETE FROM {} WHERE {} = ? AND {} AND {} = ?", t, k, live, ver);
  auto prefix = replace_all(replace_all(std::string(d.prefix_match), "{col}", k), "{arg}", "?");
  s.scan_prefix_args = 0;
  replace_all(std::string(d.prefix_match), "{arg}", "?", &s.scan_prefix_args);
  s.scan = s.text_key ? std::format("SELECT {}, {}, {} FROM {} WHERE {} AND {} ORDER BY {}{}", k, vlist, ver, t, prefix, live, k, d.order_bytes)
                      : std::format("SELECT {}, {}, {} FROM {} WHERE {} ORDER BY {}", k, vlist, ver, t, live, k);  // an integer key: no prefix
  if (!s.text_key) s.scan_prefix_args = 0;
  s.get_many = std::format("SELECT {}, {}, {} FROM {} WHERE {} AND {} IN (", k, vlist, ver, t, live, k);
  s.purge = std::format("DELETE FROM {} WHERE {} <= ?", t, e);
  s.read_version = std::format("SELECT {} FROM {} WHERE {} = ?", ver, t, k);
  if (values.size() == 1) {
    s.read_value = std::format("SELECT {} FROM {} WHERE {} = ?", vs[0], t, k);
    s.lock_value = std::format("SELECT {}, {} FROM {} WHERE {} = ?{}", vs[0], e, t, k, d.lock_suffix);
  }
  return s;
}

table_statements build_record_statements(const sql_dialect& d, std::string_view table) {
  std::array<column_def, 1> value{column_def{"value", std::string(d.text_type), false}};
  return build_table_statements(d, table, "key", d.key_text_type, value);
}

namespace {

// A type as compared: upper case, without a length or a character set ("VARCHAR(255) CHARACTER SET
// ..." and MySQL's data_type "varchar" are the same; Postgres reports "bigint" for BIGINT).
std::string type_key(std::string_view t) {
  std::string out;
  for (char c : t) out += char(std::toupper(static_cast<unsigned char>(c)));
  for (std::string_view cut : {"(", " CHARACTER SET", " COLLATE"})
    if (auto p = out.find(cut); p != out.npos) out.resize(p);
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}
bool same_name(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
}
std::string shape(std::string_view type, bool nullable, bool key) {
  return std::format("{}{}", type, key ? " PRIMARY KEY" : nullable ? " NULL" : " NOT NULL");
}
std::string fill(std::string s, std::initializer_list<std::pair<std::string_view, std::string_view>> args) {
  for (auto [k, v] : args) s = replace_all(std::move(s), k, v);
  return s;
}
std::int64_t cell_int(const sql_value& v) {
  if (auto* i = std::get_if<std::int64_t>(&v)) return *i;
  if (auto* s = std::get_if<std::string>(&v)) return std::atoll(s->c_str());
  if (auto* d = std::get_if<double>(&v)) return std::int64_t(*d);
  return 0;
}
std::string cell_text(const sql_value& v) {
  if (auto* s = std::get_if<std::string>(&v)) return *s;
  if (auto* i = std::get_if<std::int64_t>(&v)) return std::to_string(*i);
  return {};
}

}  // namespace

std::vector<found_column> found_columns(const sql_result& r) {
  std::vector<found_column> out;
  for (auto& row : r.rows) {
    if (row.size() < 4) throw storage_error(storage_errc::invalid, "storage: the dialect's columns_query must return 4 columns");
    out.push_back({cell_text(row[0]), cell_text(row[1]), cell_int(row[2]) != 0, cell_int(row[3]) != 0});
  }
  return out;
}

schema_mode schema_mode_of(std::string_view s, std::string_view what) {
  if (s == "create") return schema_mode::create;
  if (s == "validate") return schema_mode::validate;
  if (s == "off") return schema_mode::off;
  throw config_error(std::format("{}.schema \"{}\" (expected create, validate or off)", what, s));
}

schema_plan plan_schema(const sql_dialect& d, const table_statements& st, std::span<const found_column> found,
                        schema_mode mode, std::string_view what) {
  schema_plan plan;
  if (mode == schema_mode::off) return plan;
  auto q = [&](std::string_view id) { return std::format("{0}{1}{0}", d.quote, id); };
  const auto t = q(st.table);
  // What the existing rows get in a new NOT NULL column. A parenthesized constant: MySQL 8 takes a
  // TEXT default only as an expression; SQLite 3.54, Postgres and MariaDB take it as well. The
  // record version starts at 1: 0 means "absent" to compare_and_set (a read-CAS loop would spin).
  auto zero = [&](const column_def& c) -> std::string {
    if (c.name == "version") return "1";
    return type_key(c.type) == type_key(d.int_type) || type_key(c.type) == type_key(d.real_type) ? "0" : "''";
  };
  if (found.empty()) {
    if (mode == schema_mode::create)
      plan.run.push_back(st.create_table);
    else
      plan.error = std::format("{}: table {} is missing; create it with:\n  {}", what, st.table, st.create_table);
    return plan;
  }
  std::vector<std::string> wrong, add;
  std::vector<const column_def*> changed;
  for (auto& c : st.columns) {
    auto f = std::ranges::find_if(found, [&](const found_column& x) { return same_name(x.name, c.name); });
    if (f == found.end()) {
      if (mode == schema_mode::validate || c.key) {
        wrong.push_back(std::format("{}.{}: missing (expected {})", st.table, c.name, shape(c.type, c.nullable, c.key)));
        if (c.key) changed.push_back(&c);
        continue;
      }
      auto def = c.nullable ? std::string() : std::format(" NOT NULL DEFAULT ({})", zero(c));
      add.push_back(std::format("ALTER TABLE {} ADD COLUMN {} {}{}", t, q(c.name), c.type, def));
      continue;
    }
    // A key column is NOT NULL by being the key (SQLite reports INTEGER PRIMARY KEY as nullable).
    bool same = type_key(f->type) == type_key(c.type) && f->key == c.key && (c.key || f->nullable == c.nullable);
    if (!same) {
      wrong.push_back(std::format("{}.{}: expected {}, found {}", st.table, c.name, shape(c.type, c.nullable, c.key),
                                  shape(f->type, f->nullable, f->key)));
      changed.push_back(&c);
    }
  }
  if (wrong.empty()) {
    plan.run = std::move(add);
    return plan;
  }
  std::string text = std::format("{}: the table does not match the type:", what);
  for (auto& w : wrong) text += "\n  " + w;
  if (mode == schema_mode::create) {  // the library never changes a column itself: the SQL to do it
    text += "\nmigrate with db.migrate (or by hand), then start again:";
    bool key_changed = std::ranges::any_of(changed, [](const column_def* c) { return c->key; });
    if (!d.alter_column.empty() && !key_changed) {
      for (auto* c : changed) {
        bool exists = std::ranges::any_of(found, [&](const found_column& x) { return same_name(x.name, c->name); });
        if (!exists) continue;
        text += "\n  " + fill(std::string(d.alter_column), {{"{t}", t}, {"{c}", q(c->name)}, {"{type}", c->type},
                                                             {"{null}", c->nullable ? d.drop_not_null : d.set_not_null}}) + ";";
      }
      for (auto& a : add) text += "\n  " + a + ";";
    } else {  // rebuild under a new name, then rename it: renaming the old table first would move the
              // references of triggers, views and foreign keys to it (SQLite's documented procedure)
      std::string into, from;
      for (auto& c : st.columns) {
        bool exists = std::ranges::any_of(found, [&](const found_column& x) { return same_name(x.name, c.name); });
        if (!exists && c.nullable) continue;
        into += (into.empty() ? "" : ", ") + q(c.name);
        from += (from.empty() ? "" : ", ") + (exists ? q(c.name) : zero(c));
      }
      auto fresh = q(st.table + "_new");
      auto create = replace_all(std::string(st.create_table), std::format("EXISTS {}(", t), std::format("EXISTS {}(", fresh));
      text += std::format("\n  BEGIN;\n  {};\n  INSERT INTO {}({}) SELECT {} FROM {};\n  DROP TABLE {};\n  ALTER TABLE {} RENAME TO {};\n  COMMIT;",
                          create, fresh, into, from, t, t, fresh, t);
    }
  }
  plan.error = std::move(text);
  return plan;
}

}  // namespace cbot::storage
