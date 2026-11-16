export module probe.reply;
import cbot.prelude;
using namespace cbot::prelude;
export void probe(router& r) { r.on_text([](context& c) -> task<> { co_await c.reply("ok"); }); }
