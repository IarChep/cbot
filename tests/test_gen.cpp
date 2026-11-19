// async_generator<T> and every() (spec phase 4, part A).
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

async_generator<int> one_two_three() {
  for (int i = 1; i <= 3; ++i) {
    co_await sleep(1ms);
    co_yield i;
  }
}

async_generator<int> one_then_fail() {
  co_yield 1;
  throw std::runtime_error("gen");
}

task<std::vector<std::optional<int>>> drain(async_generator<int> g, int n) {
  std::vector<std::optional<int>> out;
  for (int i = 0; i < n; ++i) out.push_back(co_await g.next());
  co_return out;
}

task<void> next_twice(async_generator<int> g, std::optional<int>& first) {
  first = co_await g.next();
  co_await g.next();
}

}  // namespace

int main() {
  {  // values, then nullopt
    event_loop loop;
    auto got = loop.run(drain(one_two_three(), 5));
    std::vector<std::optional<int>> want{1, 2, 3, std::nullopt, std::nullopt};
    expect(got == want, "async_generator: 1, 2, 3, then nullopt");
  }
  {  // an exception in the body reaches next()
    event_loop loop;
    std::optional<int> first;
    expect_throws<std::runtime_error>([&] { loop.run(next_twice(one_then_fail(), first)); }, "async_generator: exception");
    expect(first == 1, "async_generator: value before the exception");
  }
  {  // every(): ticks on manual time; leaving the loop early frees the generator's frame
    long before = live_frames();
    {
      event_loop loop;
      loop.use_manual_time();
      std::vector<std::size_t> ticks;
      bool finished = false;
      spawn([&]() -> task<> {
        auto g = every(10min);
        for (int i = 0; i < 3; ++i) {
          auto t = co_await g.next();
          ticks.push_back(*t);
        }
        finished = true;
      });
      loop.advance(9min);
      expect(ticks.empty(), "every: nothing before the first interval");
      loop.advance(1min);
      loop.advance(10min);
      loop.advance(10min);
      expect(ticks == std::vector<std::size_t>{1, 2, 3} && finished, "every: ticks 1, 2, 3");
    }
    if (before >= 0) expect(live_frames() == before, std::format("every: no frames left ({})", live_frames() - before));
  }
  return finish();
}
