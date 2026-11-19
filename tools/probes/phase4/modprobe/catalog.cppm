export module catalog;
import api;
export struct open_book { int id; };
export struct catalog {
  int opened = 0;
  [[=on::command("catalog")]] task<> show(context& c);
  [[=on::button{}]] task<> book(context& c, open_book b);
};
