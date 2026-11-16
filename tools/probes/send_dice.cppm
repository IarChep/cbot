export module probe.send_dice;
import cbot.prelude;
using namespace cbot::prelude;
export void probe(router& r) { r.on_text([](context& c) -> task<> { co_await c.api().send_dice({.chat_id = *c.chat_id()}); }); }
