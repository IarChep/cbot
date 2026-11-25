export module cbot.storage.providers.redis;
import std;
import cbot.core;
import cbot.net.socket;
import cbot.storage;

export namespace cbot::storage {

// RESP2 value.
struct resp_value {
  enum class kind { simple, error, integer, bulk, null, array };
  kind type = kind::null;
  std::string str;    // simple / error / bulk
  std::int64_t num = 0;
  std::vector<resp_value> items;
};

enum class resp_error { incomplete, malformed };

std::string resp_encode(const std::vector<std::string>& args);  // command as an array of bulk strings
// Parses one value from the front of `buf`; returns the bytes it used.
std::expected<std::size_t, resp_error> resp_parse(std::string_view buf, resp_value& out);

struct redis_config {
  std::string host = "127.0.0.1";
  std::uint16_t port = 6379;
  std::string password = {};  // empty = no AUTH
  int db = 0;
  std::string prefix = {};    // namespace for every key, e.g. "mybot:"
};

// Redis as a kv_store, on our own sockets (no hiredis). One connection, commands serialized;
// reconnects and retries once if the connection drops. shortcut: no TLS (rediss://) yet.
class redis final : public kv_store {
 public:
  explicit redis(redis_config cfg) : cfg_(std::move(cfg)) {}
  std::uint32_t capabilities() const noexcept override {
    return std::uint32_t(capability::ttl) | std::uint32_t(capability::cas);
  }

  // Raw command, e.g. command({"INCR", "counter"}). An error reply throws storage_error.
  task<resp_value> command(std::vector<std::string> args);

  task<std::optional<std::string>> get(std::string key, kv_opts o = {}) override;
  task<void> set(std::string key, std::string json, std::chrono::seconds ttl = {}, kv_opts o = {}) override;
  task<bool> remove(std::string key, kv_opts o = {}) override;
  task<std::vector<std::pair<std::string, std::string>>> scan(std::string prefix, kv_opts o = {}) override;
  task<std::int64_t> incr(std::string key, std::int64_t by = 1, kv_opts o = {}) override;
  task<std::optional<versioned>> get_versioned(std::string key, kv_opts o = {}) override;
  task<bool> compare_and_set(std::string key, std::uint64_t expected, std::string json, std::chrono::seconds ttl = {},
                             kv_opts o = {}) override;

 private:
  task<void> connect();
  task<resp_value> roundtrip(const std::string& wire);

  redis_config cfg_;
  std::optional<net::tcp_socket> sock_;
  std::string buf_;
  async_mutex mtx_;
};

std::shared_ptr<redis> open_redis(redis_config cfg);

// ---- the redis provider (spec 4.4, 8) ----

namespace detail {
class redis_client;  // one connection, commands pipelined (redis.cpp)
struct redis_sub;    // a subscriber connection (redis.cpp)
}

// A record space: keys "<prefix><space>\x1f<key>" (0x1F is refused in keys and space names, so the
// encoding is injective); the version of a key lives in "<key>\x1fv" with
// the same TTL, every write is one Lua script (EVALSHA), so value and version change together.
class redis_space {
 public:
  redis_space(detail::redis_client* c, std::string prefix) : c_(c), prefix_(std::move(prefix)) {}

  op<std::optional<record>> get(std::string key, record_opts o);
  op<std::uint64_t> put(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o);
  op<bool> create(std::string key, std::string value, std::chrono::milliseconds ttl, record_opts o);
  op<bool> replace(std::string key, std::string value, std::uint64_t expected, std::chrono::milliseconds ttl, record_opts o);
  op<bool> remove(std::string key, std::optional<std::uint64_t> expected, record_opts o);
  op<std::int64_t> add(std::string key, std::int64_t delta, record_opts o);
  op<std::vector<std::pair<std::string, record>>> scan(std::string prefix, record_opts o);

 private:
  detail::redis_client* c_;
  std::string prefix_;
};

// A subscription: messages go to the callback on this shard until it is destroyed.
class redis_subscription {
 public:
  explicit redis_subscription(std::unique_ptr<detail::redis_sub> s) noexcept;
  redis_subscription(redis_subscription&&) noexcept;
  redis_subscription& operator=(redis_subscription&&) noexcept;
  ~redis_subscription();

 private:
  std::unique_ptr<detail::redis_sub> s_;
};

// redis://[:password@]host[:port][/db][?prefix=p]. One connection per shard with commands
// pipelined (several in flight; a batch per round trip). Never retries: a connection lost before a
// command is sent — unavailable, after — unknown_outcome. Error replies: "not an integer" /
// WRONGTYPE — invalid, LOADING / BUSY — unavailable / timeout.
struct redis_provider {
  static constexpr capabilities caps{.ttl = true, .cas = true, .pubsub = true};
  using space = redis_space;

  std::shared_ptr<detail::redis_client> client;

  op<space> open_space(space_spec s);
  // A raw command through the pipeline; an error reply throws storage_error.
  task<resp_value> command(std::vector<std::string> args);
  task<void> publish(std::string channel, std::string message);
  task<redis_subscription> subscribe(std::string channel, std::move_only_function<void(std::string)> on_message);
  std::size_t round_trips() const noexcept;  // tests: how many batches went out
  static task<redis_provider> open(const url& u);
};

}  // namespace cbot::storage
