// Must not compile (plan 4b, module texts): the default text takes one argument, none given.
import std;
import cbot;

struct [[=cbot::module("cat")]] cat {
  struct texts {
    std::string_view title = "Catalog: {} books";
  };
  std::string show(cbot::context& c) { return c.tr(&texts::title); }
};

int main() {}
