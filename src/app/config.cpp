module cbot.config;
import std;
import cbot.error;

namespace cbot {

void validate(const config& c) {
  if (c.token.empty()) throw config_error("config: no bot token (set CBOT_TOKEN or \"token\")");
  if (c.mode == run_mode::webhook && !c.webhook.url.starts_with("https://"))
    throw config_error("config: webhook mode needs webhook.url, the public https:// address");
  static constexpr std::array levels{"debug", "info", "warn", "error"};
  if (!std::ranges::contains(levels, std::string_view(c.log_level)))
    throw config_error(std::format("config: log_level \"{}\" (expected debug, info, warn or error)", c.log_level));
  static constexpr std::array modes{"", "HTML", "Markdown", "MarkdownV2"};
  if (!std::ranges::contains(modes, std::string_view(c.parse_mode)))
    throw config_error(std::format("config: parse_mode \"{}\" (expected HTML, Markdown, MarkdownV2 or empty)", c.parse_mode));
  if (c.dialog_timeout_s < 0) throw config_error("config: dialog_timeout_s must be >= 0");
}

std::optional<std::string> env_var(std::string_view name) {
  if (const char* v = std::getenv(std::string(name).c_str()); v && *v) return std::string(v);
  return std::nullopt;
}

std::string read_config_file(const std::filesystem::path& path,
                             const std::function<std::optional<std::string>(std::string_view)>& env) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (env("CBOT_TOKEN")) return "{}";  // everything else has defaults
    throw config_error(std::format("config: cannot open '{}' (and CBOT_TOKEN is not set)", path.string()));
  }
  return std::string{std::istreambuf_iterator<char>(f), {}};
}

}  // namespace cbot
