// Everything a bot's feature code usually needs, behind one import:
//   import cbot.prelude;
//   using namespace cbot::prelude;
//   r.command("hi", [](context& c) -> task<> { co_await c.reply("hi"); });
export module cbot.prelude;
export import std;
export import cbot.error;
export import cbot.log;
export import cbot.net;
export import cbot.tg.api;
export import cbot.storage;
export import cbot.bot.router;
export import cbot.bot.queue;
export import cbot.bot.filters;
export import cbot.bot.jobs;
export import cbot.bot.antiflood;
export import cbot.bot.i18n;

export namespace cbot::prelude {

// coroutines
using net::task;
using net::sleep;
using net::spawn;
using net::run_blocking;

// routing
using cbot::context;
using cbot::router;
using cbot::predicate;
using cbot::markup;
using cbot::html;
using cbot::next;
using cbot::media_kind;
using cbot::kind_of;
using cbot::update_queue;
using cbot::F;
using cbot::jobs_t;
using cbot::i18n;
using cbot::antiflood;
using cbot::deep_link;

// Telegram building blocks
using tg::input_file;
using tg::keyboard;
using tg::reply_keyboard;
using tg::remove_keyboard;
using tg::sent_message;

// the rest by short name: tg::send_photo, tg::message, storage::get<T>, log::info, ...
// Any Bot API method: co_await c(tg::send_dice{...}), c.api().send_dice({...}) or c.reply(tg::send_photo{...}).
namespace tg = cbot::tg;
namespace storage = cbot::storage;
namespace log = cbot::log;

}  // namespace cbot::prelude
