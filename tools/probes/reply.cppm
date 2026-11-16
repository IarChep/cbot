export module probe.reply;
import cbot;
using namespace cbot;
export void probe(router& r) { r.on_text([](context& c) -> task<> { co_await c.reply("ok"); }); }
