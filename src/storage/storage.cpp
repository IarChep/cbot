module cbot.storage;
import std;
import cbot.error;
import cbot.core;

namespace cbot::storage {

namespace {

// Error texts name the part that is wrong, never the URL itself: it may hold a password.
config_error bad_url(std::string_view why) { return config_error(std::format("storage URL: {}", why)); }

std::string decode(std::string_view s, std::string_view part) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '%') {
      out += s[i];
      continue;
    }
    unsigned v = 0;
    if (i + 2 >= s.size()) throw bad_url(std::format("bad %-escape in the {}", part));
    auto [p, ec] = std::from_chars(s.data() + i + 1, s.data() + i + 3, v, 16);
    if (ec != std::errc() || p != s.data() + i + 3) throw bad_url(std::format("bad %-escape in the {}", part));
    out += char(v);
    i += 2;
  }
  return out;
}

}  // namespace

url parse_url(std::string_view text) {
  url u;
  u.text = std::string(text);
  auto sep = text.find("://");
  auto parse_query = [&](std::string_view q) {
    for (auto kv : std::views::split(q, '&')) {
      std::string_view item(kv.begin(), kv.end());
      if (item.empty()) continue;
      auto eq = item.find('=');
      u.query[decode(item.substr(0, eq), "query")] = eq == item.npos ? "" : decode(item.substr(eq + 1), "query");
    }
  };
  if (sep == text.npos) {  // memory | sqlite:<path>[?k=v] | tiered:<a>+<b>[?k=v]
    if (auto q = text.find('?'); q != text.npos) {
      parse_query(text.substr(q + 1));
      text = text.substr(0, q);
    }
    auto colon = text.find(':');
    u.scheme = std::string(text.substr(0, colon));
    if (colon != text.npos) u.path = std::string(text.substr(colon + 1));
    if (u.scheme.empty()) throw bad_url("no scheme");
    return u;
  }
  u.scheme = std::string(text.substr(0, sep));
  if (u.scheme.empty()) throw bad_url("no scheme");
  auto rest = text.substr(sep + 3);
  if (auto q = rest.find('?'); q != rest.npos) {
    parse_query(rest.substr(q + 1));
    rest = rest.substr(0, q);
  }
  auto slash = rest.find('/');
  if (slash != rest.npos) {
    u.path = decode(rest.substr(slash + 1), "path");
    rest = rest.substr(0, slash);
  }
  if (auto at = rest.rfind('@'); at != rest.npos) {
    auto info = rest.substr(0, at);
    rest = rest.substr(at + 1);
    auto colon = info.find(':');
    u.user = decode(info.substr(0, colon), "user");
    if (colon != info.npos) u.password = decode(info.substr(colon + 1), "password");
  }
  std::string_view port;
  if (rest.starts_with('[')) {  // [IPv6]:port
    auto close = rest.find(']');
    if (close == rest.npos) throw bad_url("unclosed [ in the host");
    u.host = std::string(rest.substr(1, close - 1));
    auto after = rest.substr(close + 1);
    if (!after.empty() && after[0] != ':') throw bad_url("bad host");
    if (!after.empty()) port = after.substr(1);
  } else {
    auto colon = rest.rfind(':');
    u.host = std::string(rest.substr(0, colon));
    if (colon != rest.npos) port = rest.substr(colon + 1);
  }
  if (!port.empty()) {
    auto [p, ec] = std::from_chars(port.data(), port.data() + port.size(), u.port);
    if (ec != std::errc() || p != port.data() + port.size() || u.port == 0) throw bad_url("bad port");
  }
  return u;
}


std::uint64_t next_version(std::uint64_t old) noexcept {
  auto now = std::uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  return std::max(old + 1, now);
}

task<std::vector<std::optional<std::string>>> kv_store::get_many(std::vector<std::string> keys, kv_opts o) {
  std::vector<std::optional<std::string>> out;
  out.reserve(keys.size());
  for (auto& k : keys) out.push_back(co_await get(std::move(k), o));
  co_return out;
}

task<void> kv_store::set_many(std::vector<std::pair<std::string, std::string>> items, std::chrono::seconds ttl, kv_opts o) {
  for (auto& [k, v] : items) co_await set(std::move(k), std::move(v), ttl, o);
}

task<std::optional<versioned>> kv_store::get_versioned(std::string, kv_opts) {
  throw storage_error("this store does not support versions (get_versioned / compare_and_set)");
  co_return std::nullopt;
}

task<bool> kv_store::compare_and_set(std::string, std::uint64_t, std::string, std::chrono::seconds, kv_opts) {
  throw storage_error("this store does not support compare_and_set");
  co_return false;
}

task<std::vector<sql_result>> run_statements(sql_database& db, std::vector<sql_statement> statements) {
  std::vector<sql_result> out;
  out.reserve(statements.size());
  for (std::size_t i = 0; i < statements.size(); ++i) {
    std::exception_ptr failed;
    try {
      out.push_back(co_await db.query(std::move(statements[i].sql), std::move(statements[i].params)));
    } catch (const storage_error& e) {
      failed = std::make_exception_ptr(storage_error(std::format("statement {}: {}", i + 1, e.what())));
    }
    if (failed) std::rethrow_exception(failed);
  }
  co_return out;
}

task<std::vector<sql_result>> sql_database::pipeline(std::vector<sql_statement> statements) {
  std::vector<sql_result> out;
  co_await transaction([&](sql_database& tx) -> task<void> { out = co_await run_statements(tx, std::move(statements)); });
  co_return out;
}

}  // namespace cbot::storage
