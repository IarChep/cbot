export module cbot.net.socket;
import std;
import cbot.core;

export namespace cbot::net {

// Resolved address; storage is sockaddr_storage-sized so no OS headers leak into the interface.
struct endpoint {
  std::array<std::byte, 128> addr{};
  int len = 0;
};

// What a descriptor is ready for (bit flags).
enum class io : unsigned { read = 1, write = 2 };
constexpr io operator|(io a, io b) noexcept { return io(unsigned(a) | unsigned(b)); }
constexpr io operator&(io a, io b) noexcept { return io(unsigned(a) & unsigned(b)); }

// Suspends until `fd` (a socket another library owns: libpq, MariaDB) is ready for `want`; returns
// what is ready (an error or hang-up counts as everything wanted, so the owner reads the error).
// A timeout (0 = none) throws net_error(errc::timed_out); a stop ends the wait (stopped). One
// waiter per descriptor at a time, and not one a tcp_socket is waiting on.
task<io> wait_fd(std::intptr_t fd, io want, std::chrono::milliseconds timeout = {});

// Blocking getaddrinfo runs on the thread pool.
task<std::vector<endpoint>> resolve(std::string host, std::uint16_t port);

class tcp_socket {
 public:
  static constexpr std::uintptr_t invalid = ~std::uintptr_t{0};

  tcp_socket() = default;
  inline explicit tcp_socket(std::uintptr_t native) noexcept : s_(native) {}
  tcp_socket(tcp_socket&& o) noexcept
      : s_(std::exchange(o.s_, invalid)), timeout_(o.timeout_) {}
  inline tcp_socket& operator=(tcp_socket&& o) noexcept {
    if (this != &o) {
      close();
      s_ = std::exchange(o.s_, invalid);
      timeout_ = o.timeout_;
    }
    return *this;
  }
  inline ~tcp_socket() { close(); }

  // Tries every resolved address in turn; throws net_error with the last failure.
  static task<tcp_socket> connect(std::string host, std::uint16_t port);

  // Returns 0 on orderly EOF.
  task<std::size_t> read(std::span<char> buf);
  task<void> write_all(std::string_view data);

  // Applies to subsequent read/write; 0 = no timeout. Expiry throws net_error(errc::timed_out).
  inline void set_timeout(std::chrono::milliseconds t) noexcept { timeout_ = t; }
  void close() noexcept;
  inline bool is_open() const noexcept { return s_ != invalid; }
  // For an idle keep-alive connection: true if nothing is pending (no data, EOF or error),
  // i.e. the peer has not closed it. Never blocks.
  bool idle_alive() const noexcept;
  inline std::uintptr_t native() const noexcept { return s_; }

 private:
  std::uintptr_t s_ = invalid;
  std::chrono::milliseconds timeout_{0};
};

class tcp_listener {
 public:
  tcp_listener() = default;
  inline tcp_listener(tcp_listener&& o) noexcept : s_(std::move(o.s_)), family_(o.family_) {}
  inline tcp_listener& operator=(tcp_listener&& o) noexcept {
    s_ = std::move(o.s_);
    family_ = o.family_;
    return *this;
  }

  // `host` must be a numeric IP ("127.0.0.1", "::1", "0.0.0.0"); port 0 picks a free port.
  static tcp_listener bind(std::string host, std::uint16_t port);
  std::uint16_t port() const;
  task<tcp_socket> accept();

 private:
  tcp_socket s_;
  int family_ = 0;
};

}  // namespace cbot::net
