export module cbot.http.message;
import std;
export import cbot.http.multipart;

export namespace cbot::http {

// Header names are stored lower-case; duplicates are joined with ", ".
using headers = std::flat_map<std::string, std::string>;

struct request {
  std::string method;
  std::string target;
  headers hdrs;
  std::string body;
  std::optional<multipart_body> multipart;  // when set, sent instead of `body`, streamed
};

struct response {
  int status = 0;
  std::string reason;
  headers hdrs;
  std::string body;
};

enum class parse_error { incomplete, malformed, too_large };

// Parse one message from the front of `buf`; returns the bytes it occupied.
// Re-run from the start of the buffer when more data arrives.
// shortcut: re-parsing is O(n^2) for messages split into many reads; keep state if that ever matters
std::expected<std::size_t, parse_error> parse_response(std::string_view buf, response& out,
                                                       std::size_t max_body);
std::expected<std::size_t, parse_error> parse_request(std::string_view buf, request& out,
                                                      std::size_t max_body);

// Lazily yields (name, value) pairs from a CRLF-separated header block, values trimmed.
std::generator<std::pair<std::string_view, std::string_view>> header_lines(std::string_view block);

// Request line + headers. Adds Host, Content-Length (for POST/PUT or a non-empty body) and,
// for multipart requests, Content-Type.
std::string serialize_head(const request& r, std::string_view host);
// Head + `body` (not for multipart requests: stream chunks(*r.multipart) after the head).
std::string serialize(const request& r, std::string_view host);
// Always adds Content-Length.
std::string serialize(const response& r);

}  // namespace cbot::http
