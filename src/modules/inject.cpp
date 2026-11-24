module cbot.modules.inject;
import std;
import cbot.core;

namespace cbot::modules::detail {

task<void> run_steps(std::vector<step> steps) {
  for (auto& s : steps) co_await s();
}

}  // namespace cbot::modules::detail
