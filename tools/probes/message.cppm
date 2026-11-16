export module probe.message;
import cbot;
using namespace cbot;
export tg::message probe(tg::message a) { tg::message b = std::move(a); return b; }
