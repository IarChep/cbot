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

}  // namespace cbot::storage
