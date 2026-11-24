export module cbot.bot.update_info;
import std;
import cbot.tg.types;

export namespace cbot {

// What an update is about, found by reflection over tg::update's fields: new Bot API update kinds
// are picked up by regenerating the types, with no code here.
struct update_info {
  std::string_view kind;                 // name of the filled tg::update field: "message", "callback_query", ...; "" if none
  const tg::user* from = nullptr;        // who sent / pressed / joined
  const tg::chat* chat = nullptr;
  const tg::message* message = nullptr;  // the message itself, or the one a callback button sits on
};

update_info inspect(const tg::update& u);

// Updates with the same key are handled in order: the chat, else the user, else none (parallel).
std::optional<std::int64_t> ordering_key(const update_info& i);

}  // namespace cbot

namespace cbot {

template <class T> inline constexpr bool is_opt = false;
template <class T> inline constexpr bool is_opt<std::optional<T>> = true;
template <class T> inline constexpr bool is_opt<boxed<T>> = true;

// `&x` if `x` is a T, `&*x` if it is a filled optional<T> or boxed<T>, else nullptr.
template <class T, class F>
const T* as_ptr(const F& x) {
  if constexpr (std::same_as<F, T>)
    return &x;
  else if constexpr (std::same_as<F, std::optional<T>> || std::same_as<F, boxed<T>>)
    return x ? &*x : nullptr;
  else
    return nullptr;
}

template <class X>
void fill(update_info& out, const X& x) {
  if constexpr (std::same_as<X, tg::message>) out.message = &x;
  else if constexpr (requires { x.message; }) out.message = as_ptr<tg::message>(x.message);
  if constexpr (requires { x.chat; }) out.chat = as_ptr<tg::chat>(x.chat);
  if (!out.chat && out.message) out.chat = &out.message->chat;
  if constexpr (requires { x.from; }) out.from = as_ptr<tg::user>(x.from);
  else if constexpr (requires { x.user; }) out.from = as_ptr<tg::user>(x.user);
  if (!out.from && out.message) out.from = as_ptr<tg::user>(out.message->from);
}

// GCC 16: -Wshadow fires on the loop variable of an expansion statement in a non-template function
// (each expanded iteration re-declares it); a false positive, silenced for this function only.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
update_info inspect(const tg::update& u) {
  update_info out;
  template for (constexpr auto field : std::define_static_array(
                    std::meta::nonstatic_data_members_of(^^tg::update, std::meta::access_context::unprivileged()))) {
    using F = [:std::meta::type_of(field):];
    if constexpr (is_opt<F>) {
      if (out.kind.empty() && u.[:field:]) {
        out.kind = std::meta::identifier_of(field);
        fill(out, *u.[:field:]);
      }
    }
  }
  return out;
}
#pragma GCC diagnostic pop

std::optional<std::int64_t> ordering_key(const update_info& i) {
  if (i.chat) return i.chat->id;
  if (i.from) return i.from->id;
  return std::nullopt;
}

}  // namespace cbot
