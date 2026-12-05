#include <cstdio>
#include <thread>
import b;
struct mailer { int x = 7; };
int main() {
  mailer m;
  set_service(&m);
  bool here = has_service<mailer>() && service_ptr<mailer>()->x == 7;
  bool other = true;
  std::thread([&] { other = has_service<mailer>(); }).join();  // another thread: its own slot
  set_service<mailer>(nullptr);
  std::printf("same thread sees it: %d, other thread sees none: %d, cleared: %d\n", here, !other, !has_service<mailer>());
  return here && !other && !has_service<mailer>() ? 0 : 1;
}
