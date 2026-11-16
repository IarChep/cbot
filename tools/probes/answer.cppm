export module probe.answer;
import cbot;
using namespace cbot;
export void probe(router& r) { r.on_callback([](context& c) -> task<> { co_await c.answer("ok"); }); }
