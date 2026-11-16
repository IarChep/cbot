export module probe.answer;
import cbot.prelude;
using namespace cbot::prelude;
export void probe(router& r) { r.on_callback([](context& c) -> task<> { co_await c.answer("ok"); }); }
