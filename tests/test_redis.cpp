import std;
import cbot.error;
import cbot.core;
import cbot.net.socket;
import cbot.storage;
import cbot.storage.providers.redis;
import cbot.testing;
import cbot.testing.kv;

using namespace cbot;
using namespace cbot::net;
using storage::resp_value;
using kind = resp_value::kind;

// --- a tiny in-process Redis: enough commands to exercise the client over real sockets ---
struct fake_redis {
  std::map<std::string, std::string> data;
  std::vector<std::string> log;  // command names in order
  std::string password;
  bool drop_next = false;        // close the connection instead of answering the next command
  std::map<std::string, clock::time_point> expires;
  bool expired(const std::string& k) const {
    auto it = expires.find(k);
    return it != expires.end() && it->second <= clock::now();
  }
  void expire(const std::string& k) {
    if (expired(k)) data.erase(k), expires.erase(k);
  }
};

std::string bulk(std::string_view s) { return std::format("${}\r\n{}\r\n", s.size(), s); }

bool glob_prefix(std::string_view pattern, std::string_view key) {  // only "<escaped prefix>*"
  std::string prefix;
  for (std::size_t i = 0; i + 1 < pattern.size(); ++i) {
    if (pattern[i] == '\\') ++i;
    prefix += pattern[i];
  }
  return pattern.ends_with('*') && key.starts_with(prefix);
}

task<void> session(tcp_socket s, fake_redis& r) {
  std::string buf;
  std::array<char, 4096> tmp;
  bool authed = r.password.empty();
  for (;;) {
    resp_value cmd;
    auto p = storage::resp_parse(buf, cmd);
    if (!p) {
      auto n = co_await s.read(tmp);
      if (n == 0) co_return;
      buf.append(tmp.data(), n);
      continue;
    }
    buf.erase(0, *p);
    std::vector<std::string> a;
    for (auto& it : cmd.items) a.push_back(it.str);
    r.log.push_back(a[0]);
    if (r.drop_next) {
      r.drop_next = false;
      s.close();
      co_return;
    }
    std::string out;
    if (a[0] == "AUTH") {
      authed = a[1] == r.password;
      out = authed ? "+OK\r\n" : "-WRONGPASS invalid password\r\n";
    } else if (!authed) {
      out = "-NOAUTH Authentication required.\r\n";
    } else if (a[0] == "SELECT" || a[0] == "PING") {
      out = "+OK\r\n";
    } else if (a[0] == "GET") {
      r.expire(a[1]);
      auto it = r.data.find(a[1]);
      out = it == r.data.end() ? "$-1\r\n" : bulk(it->second);
    } else if (a[0] == "SET") {
      r.data[a[1]] = a[2];
      r.expires.erase(a[1]);
      if (a.size() == 5 && a[3] == "EX") r.expires[a[1]] = clock::now() + std::chrono::seconds(std::stoi(a[4]));
      out = "+OK\r\n";
    } else if (a[0] == "INCRBY") {
      r.expire(a[1]);
      long long n = 0;
      auto& v = r.data[a[1]];
      auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
      if (!v.empty() && (ec != std::errc() || end != v.data() + v.size())) {
        out = "-ERR value is not an integer or out of range\r\n";
      } else {
        n += std::stoll(a[2]);
        v = std::to_string(n);
        out = std::format(":{}\r\n", n);
      }
    } else if (a[0] == "DEL") {
      r.expire(a[1]);
      out = std::format(":{}\r\n", r.data.erase(a[1]));
    } else if (a[0] == "SCAN") {  // everything in one page, cursor 0
      std::string keys;
      int n = 0;
      for (auto& [k, v] : r.data)
        if (glob_prefix(a[3], k) && !r.expired(k)) ++n, keys += bulk(k);
      out = std::format("*2\r\n{}*{}\r\n{}", bulk("0"), n, keys);
    } else if (a[0] == "MGET") {
      out = std::format("*{}\r\n", a.size() - 1);
      for (std::size_t i = 1; i < a.size(); ++i) {
        auto it = r.data.find(a[i]);
        out += it == r.data.end() ? "$-1\r\n" : bulk(it->second);
      }
    } else {
      out = "-ERR unknown command '" + a[0] + "'\r\n";
    }
    co_await s.write_all(out);
  }
}

task<void> serve(tcp_listener& l, fake_redis& r) {
  for (;;) spawn(session(co_await l.accept(), r));
}

int main() {
  // ---- RESP codec ----
  expect(storage::resp_encode({"SET", "k", "v v"}) == "*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$3\r\nv v\r\n", "resp_encode");
  {
    resp_value v;
    std::string_view raw = "*4\r\n+OK\r\n:-42\r\n$-1\r\n*2\r\n$3\r\na\r\n\r\n-ERR bad\r\n";
    auto n = storage::resp_parse(raw, v);
    expect(n && *n == raw.size(), "resp_parse consumed all");
    expect(v.type == kind::array && v.items.size() == 4, "array");
    expect(v.items[0].type == kind::simple && v.items[0].str == "OK", "simple string");
    expect(v.items[1].type == kind::integer && v.items[1].num == -42, "integer");
    expect(v.items[2].type == kind::null, "null bulk");
    expect(v.items[3].items[0].str == "a\r\n" && v.items[3].items[1].type == kind::error, "binary-safe bulk + error");
    resp_value w;
    auto part = storage::resp_parse("$5\r\nab", w);
    expect(!part && part.error() == storage::resp_error::incomplete, "incomplete");
    auto bad = storage::resp_parse("?x\r\n", w);
    expect(!bad && bad.error() == storage::resp_error::malformed, "malformed");
  }

  // ---- client against the fake server ----
  event_loop loop;
  auto l = tcp_listener::bind("127.0.0.1", 0);
  fake_redis srv;
  srv.password = "s3cret";
  spawn(serve(l, srv));

  auto db = storage::open_redis({.host = "127.0.0.1", .port = l.port(), .password = "s3cret", .db = 2, .prefix = "bot:"});
  loop.run([&]() -> task<> {
    // the fake speaks plain commands; writes are Lua scripts (versions): seed the data directly
    co_await db->command({"SET", "bot:a", "1"});
    expect(srv.data.contains("bot:a"), "keys carry the prefix");
    expect(srv.log.size() >= 3 && srv.log[0] == "AUTH" && srv.log[1] == "SELECT", "AUTH and SELECT on connect");
    expect(co_await db->get("a") == "1", "get");
    expect(!(co_await db->get("missing")), "get missing");
    co_await db->command({"SET", "bot:u:2", "{}"});
    co_await db->command({"SET", "bot:u:1", "{}"});
    co_await db->command({"SET", "bot:u*x", "{}"});  // glob characters in keys must not leak into MATCH
    auto u = co_await db->scan("u:");
    expect(u.size() == 2 && u[0].first == "u:1" && u[1].first == "u:2", "scan: prefix, sorted, prefix stripped");
    bool sep = false;
    try {
      co_await db->set("a\x1fv", "1");
    } catch (const storage_error&) {
      sep = true;
    }
    expect(sep, "a key holding 0x1F (the version separator) is rejected");

    bool threw = false;
    try {
      co_await db->command({"NOPE"});
    } catch (const storage_error&) {
      threw = true;
    }
    expect(threw, "error reply -> storage_error");

    srv.drop_next = true;  // server drops the connection mid-command
    co_await db->command({"SET", "bot:after", "x"});
    expect(srv.data.contains("bot:after"), "reconnects and retries after a dropped connection");
  }());

  auto bad = storage::open_redis({.host = "127.0.0.1", .port = l.port(), .password = "wrong"});
  expect_throws<storage_error>([&] { loop.run(bad->get("x")); }, "wrong password -> storage_error");

  // The KV contract against a throwaway valkey-server, when installed (writes are Lua scripts).
  if (std::system("valkey-server --version > /dev/null 2>&1") != 0) {
    std::println("valkey-server not found: skipping the real-server checks");
    return finish();
  }
  auto port = tcp_listener::bind("127.0.0.1", 0).port();  // a free port (closed again at once)
  auto dir = std::filesystem::temp_directory_path() / std::format("cbot_valkey_{}", port);
  std::filesystem::create_directories(dir);
  auto started = std::system(std::format("valkey-server --port {} --bind 127.0.0.1 --save '' --appendonly no --dir {} "
                                         "--daemonize yes --pidfile {}/pid --logfile {}/log",
                                         port, dir.string(), dir.string(), dir.string())
                                 .c_str());
  expect(started == 0, "valkey-server starts");
  auto real = storage::open_redis({.host = "127.0.0.1", .port = port, .prefix = "t:"});
  for (int i = 0; i < 50; ++i) {  // until it accepts connections
    try {
      loop.run(real->command({"PING"}));
      break;
    } catch (const std::exception&) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  try {
    loop.run(check_kv(*real, "valkey"));
  } catch (const std::exception& e) {
    expect(false, std::format("valkey: unexpected {}", e.what()));
  }
  std::system(std::format("valkey-cli -p {} shutdown nosave > /dev/null 2>&1", port).c_str());
  std::filesystem::remove_all(dir);
  return finish();
}
