module cbot.storage.providers.redis;
import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.storage;

namespace cbot::storage {

namespace {

using kind = resp_value::kind;

std::expected<std::size_t, resp_error> parse_at(std::string_view buf, std::size_t pos, resp_value& out) {
  if (pos >= buf.size()) return std::unexpected(resp_error::incomplete);
  auto eol = buf.find("\r\n", pos);
  if (eol == std::string_view::npos) return std::unexpected(resp_error::incomplete);
  auto line = buf.substr(pos + 1, eol - pos - 1);
  auto after = eol + 2;
  auto number = [&](std::int64_t& n) {
    auto [p, ec] = std::from_chars(line.data(), line.data() + line.size(), n);
    return ec == std::errc{} && p == line.data() + line.size();
  };
  out = resp_value{};
  switch (buf[pos]) {
    case '+': out.type = kind::simple; out.str = line; return after;
    case '-': out.type = kind::error; out.str = line; return after;
    case ':':
      out.type = kind::integer;
      if (!number(out.num)) return std::unexpected(resp_error::malformed);
      return after;
    case '$': {
      std::int64_t len = 0;
      if (!number(len) || len < -1) return std::unexpected(resp_error::malformed);
      if (len == -1) return after;  // null bulk
      if (buf.size() < after + std::size_t(len) + 2) return std::unexpected(resp_error::incomplete);
      out.type = kind::bulk;
      out.str = buf.substr(after, std::size_t(len));
      return after + std::size_t(len) + 2;
    }
    case '*': {
      std::int64_t n = 0;
      if (!number(n) || n < -1) return std::unexpected(resp_error::malformed);
      if (n == -1) return after;  // null array
      out.type = kind::array;
      for (std::int64_t i = 0; i < n; ++i) {
        resp_value item;
        auto r = parse_at(buf, after, item);
        if (!r) return r;
        after = *r;
        out.items.push_back(std::move(item));
      }
      return after;
    }
    default: return std::unexpected(resp_error::malformed);
  }
}

// MATCH patterns are globs: escape the user's prefix so "*" in a key stays literal.
std::string glob_escape(std::string_view s) {
  std::string out;
  for (char c : s) {
    if (c == '*' || c == '?' || c == '[' || c == ']' || c == '\\') out += '\\';
    out += c;
  }
  return out;
}

}  // namespace

std::string resp_encode(const std::vector<std::string>& args) {
  std::string out = std::format("*{}\r\n", args.size());
  for (auto& a : args) out += std::format("${}\r\n{}\r\n", a.size(), a);
  return out;
}

std::expected<std::size_t, resp_error> resp_parse(std::string_view buf, resp_value& out) { return parse_at(buf, 0, out); }

std::shared_ptr<redis> open_redis(redis_config cfg) { return std::make_shared<redis>(std::move(cfg)); }

task<void> redis::connect() {
  sock_.reset();
  buf_.clear();
  sock_.emplace(co_await net::tcp_socket::connect(cfg_.host, cfg_.port));
  sock_->set_timeout(std::chrono::seconds(30));
  if (!cfg_.password.empty()) {
    auto r = co_await roundtrip(resp_encode({"AUTH", cfg_.password}));
    if (r.type == kind::error) {
      sock_.reset();
      throw storage_error("redis AUTH: " + r.str);
    }
  }
  if (cfg_.db != 0) {
    auto r = co_await roundtrip(resp_encode({"SELECT", std::to_string(cfg_.db)}));
    if (r.type == kind::error) throw storage_error("redis SELECT: " + r.str);
  }
}

task<resp_value> redis::roundtrip(const std::string& wire) {
  co_await sock_->write_all(wire);
  std::array<char, 16 * 1024> tmp;
  for (;;) {
    resp_value v;
    auto r = resp_parse(buf_, v);
    if (r) {
      buf_.erase(0, *r);
      co_return v;
    }
    if (r.error() == resp_error::malformed) throw storage_error("redis: malformed reply");
    auto n = co_await sock_->read(tmp);
    if (n == 0) throw net_error("redis: connection closed", std::make_error_code(std::errc::connection_reset));
    buf_.append(tmp.data(), n);
  }
}

task<resp_value> redis::command(std::vector<std::string> args) {
  auto guard = co_await mtx_.scoped();
  auto wire = resp_encode(args);
  resp_value reply;
  for (int attempt = 0;; ++attempt) {
    bool dropped = false;
    try {
      if (!sock_) co_await connect();
      reply = co_await roundtrip(wire);
    } catch (const net_error&) {
      // shortcut: a dropped connection retries the command once; Redis commands we issue are idempotent
      if (attempt > 0) throw;
      dropped = true;
    }
    if (!dropped) break;
    sock_.reset();
  }
  if (reply.type == kind::error) throw storage_error(std::format("redis {}: {}", args.empty() ? "" : args[0], reply.str));
  co_return reply;
}

task<std::optional<std::string>> redis::get(std::string key, kv_opts) {
  auto r = co_await command({"GET", cfg_.prefix + key});
  if (r.type == kind::null) co_return std::nullopt;
  co_return std::move(r.str);
}

// Versions (kv_store::get_versioned): the value stays a plain string under its key (GET and SCAN as
// before); its version lives in a companion key with the same TTL. Every write is one Lua script,
// so the two change together. Versions are µs since the epoch (< 2^53: exact in Lua's doubles).
namespace {

constexpr std::string_view version_suffix = "\x1fv";

std::string version_key(const std::string& key) { return key + std::string(version_suffix); }

// A key holding the separator could name another key's version: rejected, so versions stay out of reach.
const std::string& checked(const std::string& key) {
  if (key.find('\x1f') != key.npos) throw storage_error("redis kv: a key may not contain the byte 0x1F");
  return key;
}

// Sets KEYS[2] to max(its version + 1, now µs), with KEYS[1]'s remaining TTL.
constexpr std::string_view lua_bump = R"(
local function bump()
  local t = redis.call('TIME')
  local now = tonumber(t[1]) * 1000000 + tonumber(t[2])
  local v = math.max(tonumber(redis.call('GET', KEYS[2]) or '0') + 1, now)
  local ttl = redis.call('PTTL', KEYS[1])
  if ttl > 0 then redis.call('SET', KEYS[2], string.format('%.0f', v), 'PX', ttl)
  else redis.call('SET', KEYS[2], string.format('%.0f', v)) end
end
)";

std::string script(std::string_view body) { return std::string(lua_bump) + std::string(body); }

}  // namespace

task<void> redis::set(std::string key, std::string json, std::chrono::seconds ttl, kv_opts) {
  static const std::string lua = script(R"(
if tonumber(ARGV[2]) > 0 then redis.call('SET', KEYS[1], ARGV[1], 'EX', ARGV[2]) else redis.call('SET', KEYS[1], ARGV[1]) end
bump()
return 1)");
  auto k = cfg_.prefix + checked(key);
  co_await command({"EVAL", lua, "2", k, version_key(k), std::move(json), std::to_string(ttl.count())});
}

task<std::int64_t> redis::incr(std::string key, std::int64_t by, kv_opts) {
  static const std::string lua = script(R"(
local n = redis.call('INCRBY', KEYS[1], ARGV[1])
bump()
return n)");
  auto k = cfg_.prefix + checked(key);
  auto r = co_await command({"EVAL", lua, "2", k, version_key(k), std::to_string(by)});
  co_return r.num;
}

task<bool> redis::remove(std::string key, kv_opts) {
  static const std::string lua = R"(
local n = redis.call('DEL', KEYS[1])
redis.call('DEL', KEYS[2])
return n)";
  auto k = cfg_.prefix + checked(key);
  auto r = co_await command({"EVAL", lua, "2", k, version_key(k)});
  co_return r.num > 0;
}

task<std::optional<versioned>> redis::get_versioned(std::string key, kv_opts) {
  // a value written before versions existed counts as version 1
  static const std::string lua = R"(
local v = redis.call('GET', KEYS[1])
if not v then return false end
return {v, redis.call('GET', KEYS[2]) or '1'})";
  auto k = cfg_.prefix + checked(key);
  auto r = co_await command({"EVAL", lua, "2", k, version_key(k)});
  if (r.type != kind::array || r.items.size() != 2) co_return std::nullopt;
  std::uint64_t ver = 0;
  auto& t = r.items[1].str;
  std::from_chars(t.data(), t.data() + t.size(), ver);
  co_return versioned{std::move(r.items[0].str), ver};
}

task<bool> redis::compare_and_set(std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl,
                                  kv_opts) {
  static const std::string lua = script(R"(
local cur = 0
if redis.call('EXISTS', KEYS[1]) == 1 then cur = tonumber(redis.call('GET', KEYS[2]) or '1') end
if cur ~= tonumber(ARGV[1]) then return 0 end
if tonumber(ARGV[3]) > 0 then redis.call('SET', KEYS[1], ARGV[2], 'EX', ARGV[3]) else redis.call('SET', KEYS[1], ARGV[2]) end
bump()
return 1)");
  auto k = cfg_.prefix + checked(key);
  auto r = co_await command({"EVAL", lua, "2", k, version_key(k), std::to_string(expected), std::move(json),
                             std::to_string(ttl.count())});
  co_return r.num == 1;
}

task<std::vector<std::pair<std::string, std::string>>> redis::scan(std::string prefix, kv_opts) {
  auto pattern = glob_escape(cfg_.prefix + prefix) + "*";
  std::vector<std::string> keys;
  std::string cursor = "0";
  for (;;) {
    // named, not a braced temporary: GCC 16 ICEs on initializer lists inside looping coroutines
    std::vector<std::string> args{"SCAN", cursor, "MATCH", pattern, "COUNT", "200"};
    auto r = co_await command(std::move(args));
    if (r.type != kind::array || r.items.size() != 2) throw storage_error("redis SCAN: unexpected reply");
    cursor = r.items[0].str;
    for (auto& k : r.items[1].items)
      if (!k.str.ends_with(version_suffix)) keys.push_back(std::move(k.str));
    if (cursor == "0") break;
  }
  std::ranges::sort(keys);
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());  // SCAN may repeat keys
  std::vector<std::pair<std::string, std::string>> out;
  if (keys.empty()) co_return out;
  std::vector<std::string> mget{"MGET"};
  mget.insert(mget.end(), keys.begin(), keys.end());
  auto values = co_await command(std::move(mget));
  for (std::size_t i = 0; i < keys.size() && i < values.items.size(); ++i)
    if (values.items[i].type == kind::bulk)  // deleted between SCAN and MGET: skip
      out.emplace_back(keys[i].substr(cfg_.prefix.size()), std::move(values.items[i].str));
  co_return out;
}

}  // namespace cbot::storage
