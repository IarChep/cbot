// semaphore and channel<T> (spec phase 4, part A).
import std;
import cbot.core;
import cbot.testing;

using namespace cbot;
using namespace std::chrono_literals;

namespace {

task<void> produce(channel<int>& ch, int n) {
  for (int i = 1; i <= n; ++i) co_await ch.send(i);
  ch.close();
}

task<void> consume(channel<int>& ch, long& sum, bool& ordered) {
  int last = 0;
  for (;;) {
    auto v = co_await ch.recv();
    if (!v) break;
    if (*v != last + 1) ordered = false;
    last = *v;
    sum += *v;
  }
}

task<void> recv_into(channel<int>& ch, std::optional<std::optional<int>>& out) { out = co_await ch.recv(); }

task<void> send_catching(channel<int>& ch, int v, bool& cancelled_seen) {
  try {
    co_await ch.send(v);
  } catch (const cancelled&) {
    cancelled_seen = true;
  }
}

task<void> hold(semaphore& sem, int& inside, int& peak) {
  co_await sem.acquire();
  peak = std::max(peak, ++inside);
  co_await sleep(2ms);
  --inside;
  sem.release();
}

}  // namespace

int main() {
  {  // ordered delivery through a small buffer
    event_loop loop;
    channel<int> ch(4);
    long sum = 0;
    bool ordered = true;
    loop.run(when_all(produce(ch, 1000), consume(ch, sum, ordered)));
    expect(sum == 500500 && ordered, std::format("channel: 1..1000 in order (sum {})", sum));
  }
  {  // close wakes a waiting recv with nullopt; send after close throws
    event_loop loop;
    channel<int> ch(1);
    std::optional<std::optional<int>> got;
    loop.run([&]() -> task<> {
      scope s;
      s.spawn(recv_into(ch, got));
      co_await sleep(1ms);
      ch.close();
      co_await s.join();
    }());
    expect(got && !*got, "channel: close wakes recv with nullopt");
    expect_throws<std::logic_error>([&] { loop.run(ch.send(1)); }, "channel: send after close");
  }
  {  // a send blocked on a full channel is cancellable
    event_loop loop;
    channel<int> ch(1);
    bool seen = false;
    loop.run([&]() -> task<> {
      co_await ch.send(1);  // fills it
      scope s(scope::errors::log);
      s.spawn(send_catching(ch, 2, seen));
      co_await sleep(1ms);
      s.request_stop();
      co_await s.join();
    }());
    expect(seen, "channel: blocked send cancelled");
    auto v = loop.run(ch.recv());
    expect(v == 1, "channel: buffered value survives the cancelled send");
  }
  {  // semaphore(2) admits at most two at a time
    event_loop loop;
    semaphore sem(2);
    int inside = 0, peak = 0;
    std::vector<task<void>> ts;
    for (int i = 0; i < 6; ++i) ts.push_back(hold(sem, inside, peak));
    loop.run(when_all(std::move(ts)));
    expect(peak == 2, std::format("semaphore: peak {} == 2", peak));
  }
  return finish();
}
