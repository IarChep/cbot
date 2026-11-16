export module cbot.http.multipart;
import std;

export namespace cbot::http {

struct part {
  std::string name;
  std::string filename;      // empty = plain form field
  std::string content_type;  // empty for a file = application/octet-stream
  std::variant<std::string, std::filesystem::path> data;
};

struct multipart_body {
  std::string boundary;
  std::vector<part> parts;

  std::uint64_t content_length() const;
  std::string content_type() const { return "multipart/form-data; boundary=" + boundary; }
};

// Random 32-char boundary.
multipart_body make_multipart(std::vector<part> parts);

// The encoded body piece by piece; files are read in pieces of at most 64 KiB.
std::generator<std::span<const char>> chunks(const multipart_body& body);

}  // namespace cbot::http
