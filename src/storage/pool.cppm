// The connection pool every provider's connections go through (spec 4.3): one per shard and role,
// lazy connects, FIFO waiting with a time limit, a connection stopped half-way is reset before its
// next statement, one that lost its exchange is replaced. And the retry rule (spec 4.6).
export module cbot.storage.pool;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;

export namespace cbot::storage {

template <class C>
concept resettable = requires(C& c) {
  { c.reset() } -> std::same_as<op<void>>;
};

template <resettable C>
class pool {
  struct slot {
    std::optional<C> conn;
    bool running = false;  // a statement is in flight; still set when its caller was stopped half-way
    bool broken = false;   // reset() before the next statement
  };

 public:
  using connect_fn = std::move_only_function<op<C>()>;

  pool(std::size_t size, connect_fn connect) : slots_(size), free_count_(size), connect_(std::move(connect)) {
    if (size == 0) throw std::invalid_argument("storage pool: size 0");
    for (std::size_t i = size; i-- > 0;) free_.push_back(i);
  }
  pool(const pool&) = delete;
  pool& operator=(const pool&) = delete;

  std::chrono::milliseconds busy_timeout = default_busy_timeout;
  std::size_t size() const noexcept { return slots_.size(); }

  // A leased connection; back to the pool when destroyed.
  class lease {
   public:
    lease(lease&& o) noexcept : p_(std::exchange(o.p_, nullptr)), i_(o.i_) {}
    lease& operator=(lease&&) = delete;
    ~lease() {
      if (p_) p_->give_back(i_);
    }
    C& operator*() const noexcept { return *p_->slots_[i_].conn; }
    // An exchange is in flight (its caller was stopped half-way when this is still set at the end).
    bool in_exchange() const noexcept { return p_->slots_[i_].running; }
    // The connection was dropped after an unavailable / unknown_outcome error.
    bool lost() const noexcept { return !p_->slots_[i_].conn; }
    C* operator->() const noexcept { return &*p_->slots_[i_].conn; }

    // Runs f(connection) — an awaitable — as one exchange: a stop half-way marks the connection
    // broken, an unavailable / unknown_outcome error drops it (the next lease connects again).
    template <class F>
    auto run(F f) -> task<await_result_t<std::invoke_result_t<F&, C&>>> {
      auto& s = p_->slots_[i_];
      if (!s.conn) throw storage_error(storage_errc::unavailable, "the connection was lost earlier in this lease");
      s.running = true;
      std::exception_ptr failed;
      bool drop = false;
      try {
        if constexpr (std::is_void_v<await_result_t<std::invoke_result_t<F&, C&>>>) {
          co_await f(*s.conn);
          s.running = false;
          co_return;
        } else {
          auto r = co_await f(*s.conn);
          s.running = false;
          co_return r;
        }
      } catch (const storage_error& e) {
        drop = e.code() == storage_errc::unavailable || e.code() == storage_errc::unknown_outcome;
        failed = std::current_exception();
      } catch (...) {
        failed = std::current_exception();
      }
      s.running = false;  // the connection finished the exchange and reported an error
      if (drop) s.conn.reset();
      std::rethrow_exception(failed);
    }

   private:
    friend pool;
    lease(pool& p, std::size_t i) noexcept : p_(&p), i_(i) {}
    pool* p_;
    std::size_t i_;
  };

  task<lease> acquire() {
    if (!co_await free_count_.acquire_for(busy_timeout))
      throw storage_error(storage_errc::timeout,
                          std::format("database busy for {}: every connection is leased (a transaction still open? "
                                      "inside db.tx use the `tx` argument, not c.db())",
                                      busy_timeout));
    auto i = free_.back();
    free_.pop_back();
    lease l(*this, i);  // from here on the connection goes back whatever happens
    auto& s = slots_[i];
    if (s.conn && s.broken) {
      s.running = true;  // a reset stopped half-way leaves it broken
      try {
        co_await s.conn->reset();
      } catch (const storage_error&) {
        s.conn.reset();  // could not clean it: connect again below
      }
      s.running = false;
      s.broken = false;
    }
    if (!s.conn) s.conn.emplace(co_await connect_());
    s.broken = false;
    co_return l;
  }

 private:
  void give_back(std::size_t i) {
    auto& s = slots_[i];
    if (s.running) {  // its exchange was stopped half-way: the connection may be mid-protocol
      s.running = false;
      s.broken = true;
    }
    free_.push_back(i);
    free_count_.release();
  }

  std::vector<slot> slots_;
  std::vector<std::size_t> free_;  // indexes of idle connections
  semaphore free_count_;           // one unit per idle connection; FIFO
  connect_fn connect_;
};

// Runs f(connection) on a leased connection; once more on a fresh one if the first attempt failed
// with unavailable (never performed), or with unknown_outcome when the operation is idempotent.
template <class C, class F>
auto with_retry(pool<C>& p, bool idempotent, F f) -> task<await_result_t<std::invoke_result_t<F&, C&>>> {
  using R = await_result_t<std::invoke_result_t<F&, C&>>;
  for (int attempt = 0;; ++attempt) {
    bool retry = false;
    std::exception_ptr failed;
    {
      auto l = co_await p.acquire();
      try {
        if constexpr (std::is_void_v<R>) {
          co_await l.run(f);
          co_return;
        } else {
          co_return co_await l.run(f);
        }
      } catch (const storage_error& e) {
        retry = attempt == 0 && (e.code() == storage_errc::unavailable ||
                                 (idempotent && e.code() == storage_errc::unknown_outcome));
        failed = std::current_exception();
      }
    }
    if (!retry) std::rethrow_exception(failed);
  }
}

}  // namespace cbot::storage
