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
  s.scan = std::format("SELECT {}, {}, {} FROM {} WHERE {} AND {} ORDER BY {}{}", k, vlist, ver, t, prefix, live, k, d.order_bytes);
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

}  // namespace cbot::storage
