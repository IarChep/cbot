// Everything a bot needs, behind one import:
//   import cbot;
//   using namespace cbot;
//   namespace hello {
//   struct [[=cbot::module("hello")]] greeter {
//     [[=cbot::on::command("start", "say hi")]] std::string start(context&) { return "Hi!"; }
//   };
//   }
//   int main() { return cbot::bot<^^hello>(cbot::load_config()).run(); }   // docs/entry-point.md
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
export import cbot.bot.router;  // context, next, media kinds, command arguments
export import cbot.bot.antiflood;
export import cbot.bot.jobs;
export import cbot.bot.i18n;
export import cbot.modules;  // cbot::bot<^^ns>, [[=cbot::module]], cbot::on::*, guard, priority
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
