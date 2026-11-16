export module probe.rich_text;
import cbot;
using namespace cbot;
export tg::rich_text probe(tg::rich_text a) { tg::rich_text b = std::move(a); return b; }
