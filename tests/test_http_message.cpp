import std;
import cbot.http.message;
import cbot.testing;

using namespace cbot::http;

int main() {
  constexpr std::size_t max = 1 << 20;
  {
    std::string_view raw = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
    response r;
    auto n = parse_response(raw, r, max);
    expect(n && *n == raw.size(), "content_length: consumed");
    expect(r.status == 200 && r.reason == "OK" && r.body == "hello", "content_length: fields");
    response r2;
    auto part = parse_response(raw.substr(0, raw.size() - 2), r2, max);
    expect(!part && part.error() == parse_error::incomplete, "incomplete");
  }
  {
    std::string_view raw =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n";
    response r;
    auto n = parse_response(raw, r, max);
    expect(n && *n == raw.size() && r.body == "Wikipedia", "chunked");
    response r2;
    auto part = parse_response(raw.substr(0, raw.size() - 3), r2, max);
    expect(!part && part.error() == parse_error::incomplete, "chunked incomplete");
  }
  {
    response r;
    auto n = parse_response("HTTP/1.1 204 No Content\r\nContent-Type: x\r\nContent-Length: 0\r\n\r\n", r, max);
    expect(n && r.hdrs.at("content-type") == "x", "lowercase_keys");
  }
  {
    response r;
    auto n = parse_response("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n", r, 10);
    expect(!n && n.error() == parse_error::too_large, "too_large");
  }
  {
    response r;
    auto n = parse_response("HTTX/1.1 abc\r\n\r\n", r, max);
    expect(!n && n.error() == parse_error::malformed, "malformed");
    request q;
    auto m = parse_request("NOT HTTP\r\n\r\n", q, max);
    expect(!m && m.error() == parse_error::malformed, "malformed request");
  }
  {
    std::string first = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nab";
    std::string both = first + "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\ncd";
    response r;
    auto n = parse_response(both, r, max);
    expect(n && *n == first.size() && r.body == "ab", "pipelined");
  }
  {
    request q;
    auto n = parse_request("POST /hook HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}", q, max);
    expect(n && q.method == "POST" && q.target == "/hook" && q.body == "{}", "request_post");
  }
  {
    auto s = serialize(request{"POST", "/x", {}, "hello"}, "api.telegram.org");
    expect(s.starts_with("POST /x HTTP/1.1\r\n"), "serialize_req: request line");
    expect(s.contains("Host: api.telegram.org\r\n"), "serialize_req: host");
    expect(s.contains("Content-Length: 5\r\n"), "serialize_req: length");
    expect(s.ends_with("\r\n\r\nhello"), "serialize_req: body");
    auto rs = serialize(response{401, "Unauthorized", {}, ""});
    expect(rs.starts_with("HTTP/1.1 401 Unauthorized\r\n") && rs.contains("Content-Length: 0\r\n"),
           "serialize_resp");
  }
  {
    request q{"POST", "/upload", {}, "", multipart_body{"b", {part{"chat_id", "", "", std::string("1")}}}};
    auto h = serialize_head(q, "h");
    expect(h.contains("Content-Type: multipart/form-data; boundary=b\r\n"), "serialize_head multipart type");
    expect(h.contains(std::format("Content-Length: {}\r\n", q.multipart->content_length())),
           "serialize_head multipart length");
    expect(h.ends_with("\r\n\r\n"), "serialize_head ends with blank line");
  }
  {
    int count = 0;
    for (auto [k, v] : header_lines("A: 1\r\nB:2\r\n")) {
      ++count;
      if (count == 2) expect(k == "B" && v == "2", "header_lines trims");
    }
    expect(count == 2, "header_lines count");
  }
  return finish();
}
