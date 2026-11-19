export module shop.admin;
import tags;
export namespace shop::admin {
struct [[=cbot::entity{}]] user { long id; };
struct [[=cbot::module("admin")]] panel { int y = 2; };
}
