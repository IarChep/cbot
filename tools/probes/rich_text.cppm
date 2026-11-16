export module probe.rich_text;
import cbot.prelude;
using namespace cbot::prelude;
export tg::rich_text probe(tg::rich_text a) { tg::rich_text b = std::move(a); return b; }
