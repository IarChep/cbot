// Everything a bot needs, behind one import:
//   import cbot;
//   using namespace cbot;
//   int main() { bot b(load_config()); b.command("start", [](context&) { return "Hi!"; }); return b.run(); }
export module cbot;
export import std;
export import cbot.error;
export import cbot.log;
export import cbot.core;
export import cbot.tg.api;
export import cbot.storage;
export import cbot.storage.database;
export import cbot.config;
export import cbot.app;
export import cbot.bot.router;  // context, filters (F, predicate), handlers
export import cbot.bot.antiflood;
export import cbot.bot.jobs;
export import cbot.bot.i18n;
export import cbot.modules;  // bot modules (cbot::app<^^ns>): [[=cbot::module]], cbot::on::*, guard, priority
export import cbot.button;  // typed button data: range, max_len, button_id, signed_button, ...

export namespace cbot {

// Telegram building blocks (the rest: tg::send_photo, tg::message, ...)
using tg::input_file;
using tg::keyboard;
using tg::reply_keyboard;
using tg::remove_keyboard;
using tg::sent_message;

using storage::database;

}  // namespace cbot
