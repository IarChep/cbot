// GCC 16.2: a co_await in an operand of &&, || or ?: is evaluated eagerly (and may run before the
// left operand) when the expression is a function argument or a co_return operand; a variable
// initializer and an if condition are correct. GCC PR 101027 (and 101244, 114728, 123863).
#include <coroutine>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

std::vector<char> trace;

struct task {
  struct promise_type {
    task get_return_object() { return {}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_value(bool) {}
    void unhandled_exception() {}
  };
};
struct step {  // records its operand when awaited; resumes at once
  char name;
  bool v;
  bool await_ready() noexcept { return false; }
  bool await_suspend(std::coroutine_handle<>) noexcept { return false; }
  bool await_resume() noexcept {
    trace.push_back(name);
    return v;
  }
};
struct step_opt {  // the same, with a non-trivially destructible result
  char name;
  bool await_ready() noexcept { return false; }
  bool await_suspend(std::coroutine_handle<>) noexcept { return false; }
  std::optional<std::string> await_resume() noexcept {
    trace.push_back(name);
    return std::nullopt;
  }
};
// The operand of co_await is made by a call, which records it in lower case.
step mk(char n, bool v) {
  trace.push_back(char(n + 32));
  return {n, v};
}
step_opt mk_opt(char n) {
  trace.push_back(char(n + 32));
  return {n};
}
void use(bool) {}
int failed = 0;
void check(const char* what, std::string want) {
  std::string got(trace.begin(), trace.end());
  std::printf("%-44s want %-3s got %-3s %s\n", what, want.c_str(), got.c_str(), got == want ? "ok" : "WRONG");
  failed += got != want;
  trace.clear();
}

task inner(bool no) { co_return no && co_await mk('R', true); }

task run() {
  bool no = false;
  bool a = co_await mk('L', false) && co_await mk('R', true);
  check("variable initializer: L false", "lL");
  if (co_await mk('L', false) && co_await mk('R', true)) use(a);
  check("if condition: L false", "lL");
  use(co_await mk('L', false) && co_await mk('R', true));
  check("call argument &&: L false", "lL");
  use(co_await mk('L', true) || co_await mk('R', true));
  check("call argument ||: L true", "lL");
  use(co_await mk('L', false) ? co_await mk('R', true) : false);
  check("call argument ?:: L false", "lL");
  use(no && co_await mk('R', true));
  check("call argument, plain left false", "");
  use(co_await mk('L', true) && !(co_await mk_opt('R')).has_value());
  check("call argument, optional<string> right: order", "lLrR");
  inner(false);
  check("co_return no && co_await", "");
  co_return true;
}

int main() {
  run();
  std::printf("%d wrong\n", failed);
  return failed != 0;
}
