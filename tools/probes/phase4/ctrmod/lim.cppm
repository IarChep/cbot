export module lim;
export int send_text(int len) pre(len <= 4096) { return len; }
export struct api { int reply(int len) pre(len > 0) { return len; } };
