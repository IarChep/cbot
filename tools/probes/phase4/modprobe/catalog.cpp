module;
#include <coroutine>
module catalog;
import api;
task<> catalog::show(context& c) { c.out = 1; co_return; }
task<> catalog::book(context& c, open_book b) { c.out = b.id; ++opened; co_return; }
