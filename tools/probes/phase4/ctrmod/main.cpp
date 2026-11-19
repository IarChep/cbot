#include <contracts>
#include <cstdio>
import lim;
void handle_contract_violation(const std::contracts::contract_violation& v) { std::printf("violation: %s\n", v.comment()); }
int main() { send_text(5000); api{}.reply(0); }
