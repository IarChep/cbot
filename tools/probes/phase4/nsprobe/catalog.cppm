export module shop.catalog;
import tags;
export namespace shop {
struct [[=cbot::module("catalog")]] catalog { int x = 1; };
struct helper {};   // not a module
}
