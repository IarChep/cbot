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
export import cbot.bot.tools;

export namespace cbot::prelude {

// coroutines
using net::task;
using net::sleep;
using net::spawn;
using net::run_blocking;

// routing
using bot::context;
using bot::router;
using bot::next;
using bot::media_kind;
using bot::kind_of;
using bot::update_queue;
using bot::F;
using bot::jobs;
using bot::i18n;
using bot::antiflood;
using bot::deep_link;

// Telegram building blocks
using tg::input_file;
using tg::keyboard;
using tg::sent_message;

// the rest by short name: tg::send_photo, tg::message, storage::get<T>, log::info, ...
// Any Bot API method: co_await c(tg::send_dice{...}), c.api().send_dice({...}) or c.reply(tg::send_photo{...}).
namespace tg = cbot::tg;
namespace storage = cbot::storage;
namespace log = cbot::log;

}  // namespace cbot::prelude
