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

// ---- the redis provider ----

namespace {

// The class of an error reply.
storage_errc class_of_reply(std::string_view e) {
  if (e.contains("not an integer") || e.starts_with("WRONGTYPE") || e.contains("out of range")) return storage_errc::invalid;
  if (e.starts_with("LOADING") || e.starts_with("NOAUTH") || e.starts_with("WRONGPASS") || e.starts_with("MASTERDOWN"))
    return storage_errc::unavailable;
  if (e.starts_with("BUSY")) return storage_errc::timeout;
  return storage_errc::other;
}

}  // namespace

namespace detail {

// One connection with auto-pipelining: commands queue up while a batch is in flight, and the next
// batch goes out in one write (Redis answers in order). The connection is checked before a batch
// is sent (idle_alive), so a server restart costs nothing: nothing was sent yet.
class redis_client {
 public:
  explicit redis_client(redis_config cfg) : cfg_(std::move(cfg)) {}
  redis_client(const redis_client&) = delete;
  redis_client& operator=(const redis_client&) = delete;
  ~redis_client() { tasks_.request_stop(); }

  const redis_config& config() const noexcept { return cfg_; }
  std::size_t rounds() const noexcept { return rounds_; }

  // The reply as it came (an error reply is returned, not thrown); a lost connection throws.
  task<resp_value> call(std::vector<std::string> args) {
    auto p = std::make_shared<pending>();
    p->wire = resp_encode(args);
    queue_.push_back(p);
    if (!driving_) {
      driving_ = true;
      tasks_.spawn(drive());
    }
    co_await p->done.wait();
    if (p->err) std::rethrow_exception(p->err);
    co_return std::move(*p->reply);
  }

  // A Lua script by its SHA (loaded once; again after NOSCRIPT, which means it did not run).
  task<resp_value> script(const std::string& body, std::vector<std::string> keys_and_args, std::size_t nkeys) {
    for (int attempt = 0;; ++attempt) {
      auto& sha = shas_[body];
      if (sha.empty()) {
        std::vector<std::string> load{"SCRIPT", "LOAD", body};
        auto r = co_await call(std::move(load));
        if (r.type == kind::error) throw storage_error(class_of_reply(r.str), "redis SCRIPT LOAD: " + r.str);
        sha = r.str;
      }
      std::vector<std::string> cmd{"EVALSHA", sha, std::to_string(nkeys)};
      cmd.insert(cmd.end(), keys_and_args.begin(), keys_and_args.end());
      auto r = co_await call(std::move(cmd));
      if (r.type == kind::error && r.str.starts_with("NOSCRIPT") && attempt == 0) {
        shas_[body].clear();
        continue;
      }
      co_return r;
    }
  }

 private:
  struct pending {
    std::string wire;
    event done;
    std::optional<resp_value> reply;
    std::exception_ptr err;
  };

  task<void> drive() {
    while (!queue_.empty()) {
      std::vector<std::shared_ptr<pending>> batch(std::make_move_iterator(queue_.begin()), std::make_move_iterator(queue_.end()));
      queue_.clear();
      std::size_t answered = 0;
      bool sent = false;
      std::exception_ptr failure;
      try {
        if (!sock_ || !sock_->idle_alive()) co_await connect();
        std::string wire;
        for (auto& p : batch) wire += p->wire;
        sent = true;  // from here the server may have the commands
        co_await sock_->write_all(wire);
        for (; answered < batch.size(); ++answered) {
          batch[answered]->reply = co_await read_reply();
          batch[answered]->done.set();
        }
      } catch (const std::exception& e) {
        sock_.reset();
        failure = std::make_exception_ptr(storage_error(
            sent ? storage_errc::unknown_outcome : storage_errc::unavailable, std::format("redis: {}", e.what())));
      }
      ++rounds_;
      for (auto i = answered; i < batch.size(); ++i) {
        batch[i]->err = failure;
        batch[i]->done.set();
      }
    }
    driving_ = false;
  }

  task<void> connect() {
    sock_.reset();
    buf_.clear();
    sock_.emplace(co_await net::tcp_socket::connect(cfg_.host, cfg_.port));
    sock_->set_timeout(std::chrono::seconds(30));
    if (!cfg_.password.empty()) {
      co_await sock_->write_all(resp_encode({"AUTH", cfg_.password}));
      auto r = co_await read_reply();
      if (r.type == kind::error) {
        sock_.reset();
        throw storage_error(storage_errc::unavailable, "redis AUTH: " + r.str);
      }
    }
    if (cfg_.db != 0) {
      co_await sock_->write_all(resp_encode({"SELECT", std::to_string(cfg_.db)}));
      auto r = co_await read_reply();
      if (r.type == kind::error) throw storage_error(storage_errc::unavailable, "redis SELECT: " + r.str);
    }
  }

  task<resp_value> read_reply() {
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

  redis_config cfg_;
  std::optional<net::tcp_socket> sock_;
  std::string buf_;
  std::deque<std::shared_ptr<pending>> queue_;
  bool driving_ = false;
  std::size_t rounds_ = 0;
  std::map<std::string, std::string> shas_;  // script body -> SHA1
  scope tasks_{scope::errors::log};          // the driver; last member
};

// A subscriber: its own connection (a subscribed connection takes no other commands).
struct redis_sub {
  net::tcp_socket sock;
  std::move_only_function<void(std::string)> on_message;
  std::string buf;
  scope tasks{scope::errors::log};  // the reader; last member
  ~redis_sub() { tasks.request_stop(); }

  task<void> read_loop() {
    std::array<char, 16 * 1024> tmp;
    for (;;) {
      resp_value v;
      auto r = resp_parse(buf, v);
      if (!r) {
        if (r.error() == resp_error::malformed) co_return;
        auto n = co_await sock.read(tmp);
        if (n == 0) co_return;
        buf.append(tmp.data(), n);
        continue;
      }
      buf.erase(0, *r);
      if (v.type == kind::array && v.items.size() == 3 && v.items[0].str == "message") on_message(std::move(v.items[2].str));
    }
  }
};

}  // namespace detail

namespace {

using detail::redis_client;

// Sets KEYS[2] to max(its version + 1, now µs) with KEYS[1]'s remaining TTL; returns it as text.
constexpr std::string_view lua_bump2 = R"(
local function bump()
  local t = redis.call('TIME')
  local now = tonumber(t[1]) * 1000000 + tonumber(t[2])
  local v = math.max(tonumber(redis.call('GET', KEYS[2]) or '0') + 1, now)
  local s = string.format('%.0f', v)
  local ttl = redis.call('PTTL', KEYS[1])
  if ttl > 0 then redis.call('SET', KEYS[2], s, 'PX', ttl) else redis.call('SET', KEYS[2], s) end
  return s
end
local function write(value, ttl)
  if tonumber(ttl) > 0 then redis.call('SET', KEYS[1], value, 'PX', ttl) else redis.call('SET', KEYS[1], value) end
end
local function version()
  if redis.call('EXISTS', KEYS[1]) == 0 then return 0 end
  return tonumber(redis.call('GET', KEYS[2]) or '1')
end
)";
std::string lua(std::string_view body) { return std::string(lua_bump2) + std::string(body); }

const std::string lua_get = R"(
local v = redis.call('GET', KEYS[1])
if not v then return false end
return {v, redis.call('GET', KEYS[2]) or '1'})";
const std::string lua_put = lua("write(ARGV[1], ARGV[2]) return bump()");
const std::string lua_create = lua("if redis.call('EXISTS', KEYS[1]) == 1 then return 0 end write(ARGV[1], ARGV[2]) bump() return 1");
const std::string lua_replace = lua(R"(
local cur = version()
if cur == 0 or cur ~= tonumber(ARGV[1]) then return 0 end
write(ARGV[2], ARGV[3]) bump() return 1)");
const std::string lua_remove = lua(R"(
if ARGV[1] ~= '' then
  local cur = version()
  if cur == 0 or cur ~= tonumber(ARGV[1]) then return 0 end
end
local n = redis.call('DEL', KEYS[1])
redis.call('DEL', KEYS[2])
return n)");
const std::string lua_add = lua("local n = redis.call('INCRBY', KEYS[1], ARGV[1]) bump() return n");

std::uint64_t to_version(std::string_view t) {
  std::uint64_t v = 0;
  std::from_chars(t.data(), t.data() + t.size(), v);
  return v;
}

resp_value checked_reply(resp_value r, std::string_view what) {
  if (r.type == kind::error) throw storage_error(class_of_reply(r.str), std::format("redis {}: {}", what, r.str));
  return r;
}

std::string full_key(const std::string& prefix, std::string key) {
  if (key.find('\x1f') != key.npos) throw storage_error(storage_errc::invalid, "redis: a key may not contain the byte 0x1F");
  key.insert(0, prefix);
  return key;
}

task<std::optional<record>> r_get(redis_client& c, std::string k) {
  auto vk = version_key(k);
  auto r = checked_reply(co_await c.script(lua_get, {std::move(k), std::move(vk)}, 2), "get");
  if (r.type != kind::array || r.items.size() != 2) co_return std::nullopt;
  co_return record{std::move(r.items[0].str), to_version(r.items[1].str)};
}
task<std::uint64_t> r_put(redis_client& c, std::string k, std::string value, std::chrono::milliseconds ttl) {
  auto vk = version_key(k);
  auto r = checked_reply(co_await c.script(lua_put, {std::move(k), std::move(vk), std::move(value), std::to_string(ttl.count())}, 2), "put");
  co_return to_version(r.str);
}
task<bool> r_flag(redis_client& c, const std::string& script, std::vector<std::string> args, std::string_view what) {
  auto r = checked_reply(co_await c.script(script, std::move(args), 2), what);
  co_return r.num > 0;
}
task<std::int64_t> r_add(redis_client& c, std::string k, std::int64_t delta) {
  auto vk = version_key(k);
  auto r = checked_reply(co_await c.script(lua_add, {std::move(k), std::move(vk), std::to_string(delta)}, 2), "add");
  co_return r.num;
}
task<std::vector<std::pair<std::string, record>>> r_scan(redis_client& c, std::string space_prefix, std::string prefix) {
  auto pattern = glob_escape(space_prefix + prefix) + "*";
  std::vector<std::string> keys;
  std::string cursor = "0";
  for (;;) {
    // named, not a braced temporary: GCC 16 ICEs on initializer lists inside looping coroutines
    std::vector<std::string> args{"SCAN", cursor, "MATCH", pattern, "COUNT", "200"};
    auto r = checked_reply(co_await c.call(std::move(args)), "SCAN");
    if (r.type != kind::array || r.items.size() != 2) throw storage_error("redis SCAN: unexpected reply");
    cursor = r.items[0].str;
    // a value key's remainder after the space holds no 0x1F; a version key's does ("<key>\x1fv")
    for (auto& k : r.items[1].items)
      if (k.str.find('\x1f', space_prefix.size()) == std::string::npos) keys.push_back(std::move(k.str));
    if (cursor == "0") break;
  }
  std::ranges::sort(keys);
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());  // SCAN may repeat keys
  std::vector<std::pair<std::string, record>> out;
  if (keys.empty()) co_return out;
  std::vector<std::string> mget{"MGET"}, mver{"MGET"};
  for (auto& k : keys) {
    mget.push_back(k);
    mver.push_back(version_key(k));
  }
  auto values = checked_reply(co_await c.call(std::move(mget)), "MGET");
  auto versions = checked_reply(co_await c.call(std::move(mver)), "MGET");
  for (std::size_t i = 0; i < keys.size() && i < values.items.size(); ++i)
    if (values.items[i].type == kind::bulk) {  // deleted between SCAN and MGET: skip
      auto ver = i < versions.items.size() && versions.items[i].type == kind::bulk ? to_version(versions.items[i].str) : 1;
      out.emplace_back(keys[i].substr(space_prefix.size()), record{std::move(values.items[i].str), ver});
    }
  co_return out;
}

}  // namespace

op<std::optional<record>> redis_space::get(std::string key, record_opts) { return r_get(*c_, full_key(prefix_, std::move(key))); }
op<std::uint64_t> redis_space::put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts) {
  return r_put(*c_, full_key(prefix_, std::move(key)), std::move(value), ttl);
}
op<bool> redis_space::create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts) {
  auto k = full_key(prefix_, std::move(key));
  auto vk = version_key(k);
  return r_flag(*c_, lua_create, {std::move(k), std::move(vk), std::move(value), std::to_string(ttl.count())}, "create");
}
op<bool> redis_space::replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl,
                              record_opts) {
  auto k = full_key(prefix_, std::move(key));
  auto vk = version_key(k);
  return r_flag(*c_, lua_replace, {std::move(k), std::move(vk), std::to_string(expected), std::move(value), std::to_string(ttl.count())},
                "replace");
}
op<bool> redis_space::remove(std::string key, std::optional<std::uint64_t> expected, record_opts) {
  auto k = full_key(prefix_, std::move(key));
  auto vk = version_key(k);
  return r_flag(*c_, lua_remove, {std::move(k), std::move(vk), expected ? std::to_string(*expected) : std::string()}, "remove");
}
op<std::int64_t> redis_space::add(std::string key, std::int64_t delta, record_opts) {
  return r_add(*c_, full_key(prefix_, std::move(key)), delta);
}
op<std::vector<std::pair<std::string, record>>> redis_space::scan(std::string prefix, record_opts) {
  return r_scan(*c_, prefix_, std::move(prefix));
}

redis_subscription::redis_subscription(std::unique_ptr<detail::redis_sub> s) noexcept : s_(std::move(s)) {}
redis_subscription::redis_subscription(redis_subscription&&) noexcept = default;
redis_subscription& redis_subscription::operator=(redis_subscription&&) noexcept = default;
redis_subscription::~redis_subscription() = default;

op<redis_space> redis_provider::open_space(space_spec s) {
  if (s.name.find('\x1f') != s.name.npos) throw storage_error(storage_errc::invalid, "redis: bad space name");
  // 0x1F, which neither keys nor space names may hold, ends the space name: (space, key) -> one
  // Redis key, and two spaces never share a key ("a" + "b:c" is not "a:b" + "c")
  return redis_space(client.get(), client->config().prefix + s.name + "\x1f");
}

task<resp_value> redis_provider::command(std::vector<std::string> args) {
  auto what = args.empty() ? std::string() : args[0];
  co_return checked_reply(co_await client->call(std::move(args)), what);
}

task<void> redis_provider::publish(std::string channel, std::string message) {
  std::vector<std::string> cmd{"PUBLISH", std::move(channel), std::move(message)};
  co_await command(std::move(cmd));
}

task<redis_subscription> redis_provider::subscribe(std::string channel, std::move_only_function<void(std::string)> on_message) {
  auto s = std::make_unique<detail::redis_sub>();
  auto& cfg = client->config();
  try {
    s->sock = co_await net::tcp_socket::connect(cfg.host, cfg.port);
  } catch (const net_error& e) {
    throw storage_error(storage_errc::unavailable, std::format("redis subscribe: {}", e.what()));
  }
  std::string wire;
  if (!cfg.password.empty()) wire += resp_encode({"AUTH", cfg.password});
  wire += resp_encode({"SUBSCRIBE", channel});
  co_await s->sock.write_all(wire);
  // the confirmations (AUTH, then ["subscribe", channel, 1]) before the first message
  std::array<char, 4096> tmp;
  for (int confirmations = cfg.password.empty() ? 1 : 2; confirmations > 0;) {
    resp_value v;
    auto r = resp_parse(s->buf, v);
    if (!r) {
      auto n = co_await s->sock.read(tmp);
      if (n == 0) throw storage_error(storage_errc::unavailable, "redis subscribe: connection closed");
      s->buf.append(tmp.data(), n);
      continue;
    }
    s->buf.erase(0, *r);
    if (v.type == kind::error) throw storage_error(class_of_reply(v.str), "redis subscribe: " + v.str);
    --confirmations;
  }
  s->on_message = std::move(on_message);
  s->tasks.spawn(s->read_loop());
  co_return redis_subscription(std::move(s));
}

std::size_t redis_provider::round_trips() const noexcept { return client->rounds(); }

task<redis_provider> redis_provider::open(const url& u) {
  if (u.scheme != "redis") throw config_error("storage URL: expected redis://");
  redis_config c;
  for (auto& [k, v] : u.query) {
    if (k == "pool") continue;
    if (k != "prefix") throw config_error("storage URL: the redis options are ?prefix= (and the engine's ?pool=)");
    c.prefix = v;
  }
  if (c.prefix.find('\x1f') != c.prefix.npos) throw config_error("storage URL: a redis prefix may not contain the byte 0x1F");
  c.password = u.password;
  if (!u.path.empty()) {
    auto [p, ec] = std::from_chars(u.path.data(), u.path.data() + u.path.size(), c.db);
    if (ec != std::errc() || p != u.path.data() + u.path.size()) throw config_error("storage URL: bad redis database number");
  }
  if (u.port) c.port = u.port;
  if (!u.host.empty()) c.host = u.host;
  redis_provider p;
  p.client = std::make_shared<redis_client>(std::move(c));
  co_return p;
}

}  // namespace cbot::storage
