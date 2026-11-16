export module probe.message;
import cbot.prelude;
using namespace cbot::prelude;
export tg::message probe(tg::message a) { tg::message b = std::move(a); return b; }
