// States (FSM): a stored state per (chat, user). While it is set, the rules for that state take the
// user's updates first. Unlike ask() (the dialogs example) a state lives in storage, so a flow
// survives a restart of the bot, and it can span any number of handlers.
export module examples.states;
import std;
import cbot;

export namespace examples::states {

enum class order_step { size, address };
struct order {  // data kept with the state
  std::string size;
};

struct [[=cbot::module("states")]] states {
  [[=cbot::on::command("order", "Order a t-shirt (survives a restart)")]] cbot::task<> start(cbot::context& c);
  [[=cbot::on::state(order_step::size)]] cbot::task<> size(cbot::context& c);
  [[=cbot::on::state(order_step::address)]] cbot::task<> address(cbot::context& c);
};

}  // namespace examples::states
