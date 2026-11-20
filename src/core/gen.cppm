// Async generators: coroutines that co_await between their co_yields (spec phase 4, part A).
export module cbot.core.gen;
import std;
export import cbot.core.loop;

export namespace cbot {

//   auto g = every(1min);
//   while (auto tick = co_await g.next()) { ... }
// Lazy: the body runs only inside next(), with the stop token of the coroutine awaiting that
// next(). Destroying the generator destroys a suspended body.
template <class T>
class [[nodiscard]] async_generator {
 public:
  struct promise_type : detail::promise_base {
    std::optional<T> value;
    async_generator get_return_object() noexcept {
      return async_generator(std::coroutine_handle<promise_type>::from_promise(*this));
    }
    // co_yield: park the value and jump back to the consumer (symmetric transfer)
    final_awaiter yield_value(T v) {
      value.emplace(std::move(v));
      return {};
    }
    void return_void() noexcept {}
  };
  using handle_type = std::coroutine_handle<promise_type>;

  async_generator(async_generator&& o) noexcept : h_(std::exchange(o.h_, {})) {}
  async_generator& operator=(async_generator&& o) noexcept {
    if (this != &o) {
      if (h_) h_.destroy();
      h_ = std::exchange(o.h_, {});
    }
    return *this;
  }
  ~async_generator() {
    if (h_) h_.destroy();
  }

  struct next_awaiter {
    handle_type h;
    bool await_ready() const noexcept { return !h || h.done(); }
    template <class P>
    std::coroutine_handle<> await_suspend(std::coroutine_handle<P> consumer) noexcept {
      auto& p = h.promise();
      p.continuation = consumer;
      p.parent = detail::base_of(consumer);  // a stop in the body goes up the consumer's chain
      // the current consumer's token, every time: a token must not outlive its source, and the
      // generator may outlive the scope of an earlier consumer
      if constexpr (requires { consumer.promise().stop; }) p.stop = consumer.promise().stop;
      return h;
    }
    std::optional<T> await_resume() {
      if (!h) return std::nullopt;
      auto& p = h.promise();
      if (p.exc) std::rethrow_exception(std::exchange(p.exc, nullptr));
      std::optional<T> v = std::move(p.value);
      p.value.reset();
      return v;  // nullopt once the body has returned
    }
  };
  // The next value, or nullopt when the body has finished; rethrows what the body threw.
  next_awaiter next() noexcept { return {h_}; }

 private:
  explicit async_generator(handle_type h) noexcept : h_(h) {}
  handle_type h_;
};

// Ticks 1, 2, 3, ... every `interval`, on fixed deadlines (a slow consumer gets the missed ticks
// back to back, it does not shift the schedule).
async_generator<std::size_t> every(std::chrono::milliseconds interval);

}  // namespace cbot
