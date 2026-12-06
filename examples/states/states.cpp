module examples.states;
import std;
import cbot;

namespace examples::states {

cbot::task<> states::start(cbot::context& c) {
  co_await c.state().set(order_step::size);
  co_await c.reply("Which size: S, M or L? (/cancel to stop)");
}

cbot::task<> states::size(cbot::context& c) {
  std::string size(c.text());
  if (size != "S" && size != "M" && size != "L") {
    // The state stays: the next message comes here again, commands too (state rules come before
    // commands); /cancel is the way out.
    co_await c.reply("S, M or L, please. Or /cancel to stop.");
    co_return;
  }
  co_await c.state().set(order_step::address, order{size});  // the next state and its data, one write
  co_await c.reply("Where should we deliver it?");
}

cbot::task<> states::address(cbot::context& c) {
  auto o = co_await c.state().data<order>();
  co_await c.state().clear();  // /cancel clears it too
  co_await c.reply(std::format("Ordered: size {} to {}.", o.size, c.text()));
}

}  // namespace examples::states
