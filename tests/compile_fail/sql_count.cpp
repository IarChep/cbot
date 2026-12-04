// Must not compile (spec I.3): one `?`, no argument. ctest checks the compiler's message.
import std;
import cbot.core;
import cbot.storage.database;

cbot::task<void> f(cbot::storage::database& db) { (void)co_await db.one<int>("SELECT ? + 1"); }

int main() {}
