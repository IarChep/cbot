// Everything a bot needs, behind one import:
//   import cbot;
//   using namespace cbot;
//   int main() { bot b(load_config()); b.command("start", [](context&) { return "Hi!"; }); return b.run(); }
export module cbot;
export import std;
export import cbot.error;
export import cbot.log;
export import cbot.net;
export import cbot.tg.api;
export import cbot.storage;
export import cbot.storage.database;
export import cbot.config;
export import cbot.app;
export import cbot.bot.router;  // context, filters (F, predicate), handlers
export import cbot.bot.antiflood;
export import cbot.bot.jobs;
export import cbot.bot.i18n;

export namespace cbot {

// coroutines
using net::task;
using net::sleep;
using net::spawn;
using net::all;
using net::event;
using net::run_blocking;

// Telegram building blocks (the rest: tg::send_photo, tg::message, ...)
using tg::input_file;
using tg::keyboard;
using tg::reply_keyboard;
using tg::remove_keyboard;
using tg::sent_message;

using storage::database;

}  // namespace cbot
