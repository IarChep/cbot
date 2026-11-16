module cbot.http.message;
import std;

namespace cbot::http {

namespace {

constexpr std::size_t max_head = 64 * 1024;

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}

std::string lower(std::string_view s) {
  std::string out(s);
  for (auto& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool icontains(std::string_view hay, std::string_view needle) {
  return lower(hay).contains(lower(needle));
}

struct head {
  std::string_view start_line;
  std::string_view header_block;
  std::size_t size;  // including the blank line
};

std::expected<head, parse_error> split_head(std::string_view buf) {
  auto end = buf.find("\r\n\r\n");
  if (end == std::string_view::npos)
    return std::unexpected(buf.size() > max_head ? parse_error::too_large : parse_error::incomplete);
  auto first = buf.find("\r\n");
  std::string_view block = first < end ? buf.substr(first + 2, end + 2 - (first + 2)) : std::string_view{};
  return head{buf.substr(0, first), block, end + 4};
}

std::expected<void, parse_error> parse_headers(std::string_view block, headers& out) {
  for (auto line : block | std::views::split(std::string_view("\r\n"))) {
    std::string_view l(line.begin(), line.end());
    if (l.empty()) continue;
    if (!l.contains(':')) return std::unexpected(parse_error::malformed);
  }
  for (auto [k, v] : header_lines(block)) {
    auto key = lower(k);
    if (auto it = out.find(key); it != out.end())
      it->second.append(", ").append(v);
    else
      out.emplace(std::move(key), std::string(v));
  }
  return {};
}

// Decodes the body after the head; returns total bytes consumed (head + body).
std::expected<std::size_t, parse_error> parse_body(std::string_view buf, std::size_t head_size,
                                                   const headers& hdrs, std::string& body,
                                                   std::size_t max_body) {
  body.clear();
  if (auto te = hdrs.find("transfer-encoding"); te != hdrs.end() && icontains(te->second, "chunked")) {
    std::size_t pos = head_size;
    for (;;) {
      auto eol = buf.find("\r\n", pos);
      if (eol == std::string_view::npos) return std::unexpected(parse_error::incomplete);
      auto size_str = buf.substr(pos, eol - pos);
      size_str = size_str.substr(0, size_str.find(';'));  // drop chunk extensions
      std::size_t n = 0;
      auto [p, ec] = std::from_chars(size_str.data(), size_str.data() + size_str.size(), n, 16);
      if (ec != std::errc{} || size_str.empty()) return std::unexpected(parse_error::malformed);
      pos = eol + 2;
      if (n == 0) {
        // trailers end with an empty line
        for (;;) {
          auto tl = buf.find("\r\n", pos);
          if (tl == std::string_view::npos) return std::unexpected(parse_error::incomplete);
          bool empty = tl == pos;
          pos = tl + 2;
          if (empty) return pos;
        }
      }
      if (body.size() + n > max_body) return std::unexpected(parse_error::too_large);
      if (buf.size() < pos + n + 2) return std::unexpected(parse_error::incomplete);
      body.append(buf.substr(pos, n));
      if (buf.substr(pos + n, 2) != "\r\n") return std::unexpected(parse_error::malformed);
      pos += n + 2;
    }
  }
  std::size_t len = 0;
  if (auto cl = hdrs.find("content-length"); cl != hdrs.end()) {
    auto v = trim(cl->second);
    auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), len);
    if (ec != std::errc{} || p != v.data() + v.size()) return std::unexpected(parse_error::malformed);
  }
  // shortcut: no Content-Length and not chunked = empty body (read-until-close is not supported;
  // Telegram always sends a length)
  if (len > max_body) return std::unexpected(parse_error::too_large);
  if (buf.size() < head_size + len) return std::unexpected(parse_error::incomplete);
  body.assign(buf.substr(head_size, len));
  return head_size + len;
}

}  // namespace

std::generator<std::pair<std::string_view, std::string_view>> header_lines(std::string_view block) {
  for (auto line : block | std::views::split(std::string_view("\r\n"))) {
    std::string_view l(line.begin(), line.end());
    auto colon = l.find(':');
    if (colon == std::string_view::npos) continue;
    co_yield {trim(l.substr(0, colon)), trim(l.substr(colon + 1))};
  }
}

std::expected<std::size_t, parse_error> parse_response(std::string_view buf, response& out,
                                                       std::size_t max_body) {
  auto h = split_head(buf);
  if (!h) return std::unexpected(h.error());
  // "HTTP/1.1 200 OK"
  auto line = h->start_line;
  if (!line.starts_with("HTTP/1.") || line.size() < 12 || line[8] != ' ')
    return std::unexpected(parse_error::malformed);
  auto code = line.substr(9, 3);
  int status = 0;
  auto [p, ec] = std::from_chars(code.data(), code.data() + 3, status);
  if (ec != std::errc{} || p != code.data() + 3) return std::unexpected(parse_error::malformed);
  out = response{};
  out.status = status;
  out.reason = std::string(trim(line.substr(12)));
  if (auto r = parse_headers(h->header_block, out.hdrs); !r) return std::unexpected(r.error());
  return parse_body(buf, h->size, out.hdrs, out.body, max_body);
}

std::expected<std::size_t, parse_error> parse_request(std::string_view buf, request& out,
                                                      std::size_t max_body) {
  auto h = split_head(buf);
  if (!h) return std::unexpected(h.error());
  // "POST /path HTTP/1.1"
  auto line = h->start_line;
  auto sp1 = line.find(' ');
  auto sp2 = line.rfind(' ');
  if (sp1 == std::string_view::npos || sp1 == sp2 || !line.substr(sp2 + 1).starts_with("HTTP/1."))
    return std::unexpected(parse_error::malformed);
  out = request{};
  out.method = std::string(line.substr(0, sp1));
  out.target = std::string(line.substr(sp1 + 1, sp2 - sp1 - 1));
  if (out.method.empty() || out.target.empty()) return std::unexpected(parse_error::malformed);
  if (auto r = parse_headers(h->header_block, out.hdrs); !r) return std::unexpected(r.error());
  return parse_body(buf, h->size, out.hdrs, out.body, max_body);
}

std::string serialize_head(const request& r, std::string_view host) {
  std::string s = std::format("{} {} HTTP/1.1\r\nHost: {}\r\n", r.method, r.target, host);
  for (auto [k, v] : r.hdrs)
    if (k != "host" && k != "content-length" && !(r.multipart && k == "content-type"))
      s += std::format("{}: {}\r\n", k, v);
  if (r.multipart)
    s += std::format("Content-Type: {}\r\nContent-Length: {}\r\n", r.multipart->content_type(),
                     r.multipart->content_length());
  else if (!r.body.empty() || r.method == "POST" || r.method == "PUT")
    s += std::format("Content-Length: {}\r\n", r.body.size());
  s += "\r\n";
  return s;
}

std::string serialize(const request& r, std::string_view host) {
  if (r.multipart) throw std::logic_error("serialize: multipart requests are streamed");
  return serialize_head(r, host) + r.body;
}

std::string serialize(const response& r) {
  std::string s = std::format("HTTP/1.1 {} {}\r\n", r.status, r.reason);
  for (auto [k, v] : r.hdrs)
    if (k != "content-length") s += std::format("{}: {}\r\n", k, v);
  s += std::format("Content-Length: {}\r\n\r\n", r.body.size());
  s += r.body;
  return s;
}

}  // namespace cbot::http
