export module cbot.log;
import std;
import cbot.error;

export namespace cbot::log {

enum class level { debug, info, warn, error };

// Format string that also captures the caller's location (no macros needed).
template <class... A>
struct fmt {
  std::format_string<A...> str;
  std::source_location loc;
  template <class S>
    requires std::convertible_to<const S&, std::string_view>
  consteval fmt(const S& s, std::source_location l = std::source_location::current())
      : str(s), loc(l) {}
};

}  // namespace cbot::log

namespace cbot::log {

std::atomic<level> g_level{level::info};
std::mutex g_out;

void write(level lv, const std::source_location& loc, std::string_view msg) {
  static constexpr std::string_view tags[] = {"D", "I", "W", "E"};
  std::string_view file = loc.file_name();
  if (auto p = file.find_last_of("/\\"); p != std::string_view::npos) file.remove_prefix(p + 1);
  auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  std::lock_guard lock(g_out);
  std::println(std::cerr, "{:%H:%M:%S} [{}] {}:{} {}", now, tags[std::to_underlying(lv)], file,
               loc.line(), msg);
}

template <class... A>
void emit(level lv, const fmt<std::type_identity_t<A>...>& f, A&&... a) {
  if (lv < g_level.load(std::memory_order_relaxed)) return;
  write(lv, f.loc, std::format(f.str, std::forward<A>(a)...));
}

}  // namespace cbot::log

export namespace cbot::log {

void set_level(level lv) { g_level.store(lv); }
level get_level() { return g_level.load(); }

template <class... A>
void debug(fmt<std::type_identity_t<A>...> f, A&&... a) { emit(level::debug, f, std::forward<A>(a)...); }
template <class... A>
void info(fmt<std::type_identity_t<A>...> f, A&&... a) { emit(level::info, f, std::forward<A>(a)...); }
template <class... A>
void warn(fmt<std::type_identity_t<A>...> f, A&&... a) { emit(level::warn, f, std::forward<A>(a)...); }
template <class... A>
void error(fmt<std::type_identity_t<A>...> f, A&&... a) { emit(level::error, f, std::forward<A>(a)...); }

// Logs an exception; cbot::error also gets its captured stack trace.
void exception(const std::exception& e,
               std::source_location loc = std::source_location::current()) {
  if (auto* ce = dynamic_cast<const cbot::error*>(&e))
    write(level::error, loc, std::format("{}\n{}", e.what(), ce->trace));
  else
    write(level::error, loc, e.what());
}

// For catch (...): logs whatever was thrown, never throws itself.
void exception(std::exception_ptr e, std::source_location loc = std::source_location::current()) {
  if (!e) return;
  try {
    std::rethrow_exception(e);
  } catch (const std::exception& x) {
    exception(x, loc);
  } catch (...) {
    write(level::error, loc, "non-standard exception");
  }
}

}  // namespace cbot::log

// The contract violation handler (C++26), replacing the default one in every program that links
// cbot: the violation is logged; the evaluation semantic then decides (enforce: the program ends,
// observe: it goes on). extern "C++" attaches it to the global module, where the runtime looks.
extern "C++" void handle_contract_violation(const std::contracts::contract_violation& v) {
  auto loc = v.location();
  cbot::log::write(cbot::log::level::error, loc,
                   std::format("contract violated: {} at {}:{}", v.comment(), loc.file_name(), loc.line()));
}
