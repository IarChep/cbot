// The Bot API client: one module assembled from partitions (send_* return sent_message, which
// holds an api& — separate modules would import each other).
export module cbot.tg.api;
export import :core;
export import :sent_message;
export import :methods;
export import :keyboard;
export import cbot.tg.methods;  // every Bot API method (params structs) and, through it, every type
