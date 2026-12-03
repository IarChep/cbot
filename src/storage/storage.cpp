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

std::string tiered_part(std::string_view url) {
  std::string out;
  for (char c : url) {
    if (c == '%') out += "%25";
    else if (c == '+') out += "%2B";
    else if (c == '?') out += "%3F";
    else out += c;
  }
  return out;
}

std::string tiered_unpart(std::string_view part) {
  std::string out;
  for (std::size_t i = 0; i < part.size(); ++i) {
    auto rest = part.substr(i);
    if (rest.starts_with("%25")) out += '%', i += 2;
    else if (rest.starts_with("%2B")) out += '+', i += 2;
    else if (rest.starts_with("%3F")) out += '?', i += 2;
    else out += part[i];
  }
  return out;
}

std::uint64_t next_version(std::uint64_t old) noexcept {
  auto now = std::uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  return std::max(old + 1, now);
}

}  // namespace cbot::storage
