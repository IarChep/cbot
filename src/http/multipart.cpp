module cbot.http.multipart;
import std;

namespace cbot::http {

namespace {

constexpr std::size_t file_piece = 64 * 1024;

// Names come from users (file names): no quotes or line breaks may reach the header.
std::string header_safe(std::string_view s) {
  std::string out;
  for (char c : s) {
    if (c == '"') out += "%22";
    else if (c != '\r' && c != '\n') out += c;
  }
  return out;
}

std::string part_header(const multipart_body& b, const part& p) {
  std::string h = std::format("--{}\r\nContent-Disposition: form-data; name=\"{}\"", b.boundary, header_safe(p.name));
  if (!p.filename.empty()) {
    h += std::format("; filename=\"{}\"\r\nContent-Type: {}\r\n", header_safe(p.filename),
                     p.content_type.empty() ? "application/octet-stream" : header_safe(p.content_type));
  } else {
    h += "\r\n";
  }
  h += "\r\n";
  return h;
}

std::uint64_t data_size(const part& p) {
  if (auto* s = std::get_if<std::string>(&p.data)) return s->size();
  return std::filesystem::file_size(std::get<std::filesystem::path>(p.data));
}

std::string closing(const multipart_body& b) { return std::format("--{}--\r\n", b.boundary); }

}  // namespace

std::uint64_t multipart_body::content_length() const {
  std::uint64_t n = closing(*this).size();
  for (auto& p : parts) n += part_header(*this, p).size() + data_size(p) + 2;
  return n;
}

multipart_body make_multipart(std::vector<part> parts) {
  static constexpr std::string_view alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
  thread_local std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<std::size_t> pick(0, alphabet.size() - 1);
  std::string boundary(32, ' ');
  for (auto& c : boundary) c = alphabet[pick(rng)];
  return {std::move(boundary), std::move(parts)};
}

std::generator<std::span<const char>> chunks(const multipart_body& body) {
  static constexpr std::string_view crlf = "\r\n";
  for (auto& p : body.parts) {
    auto header = part_header(body, p);
    co_yield std::span<const char>(header);
    if (auto* s = std::get_if<std::string>(&p.data)) {
      co_yield std::span<const char>(*s);
    } else {
      // shortcut: reads the file on the calling (loop) thread in 64 KiB pieces — fast from page
      // cache; move to run_blocking if uploads from slow disks ever stall the loop
      auto& path = std::get<std::filesystem::path>(p.data);
      std::ifstream f(path, std::ios::binary);
      if (!f) throw std::runtime_error(std::format("cannot open '{}'", path.string()));
      std::vector<char> buf(file_piece);
      while (f) {
        f.read(buf.data(), std::streamsize(buf.size()));
        if (auto n = std::size_t(f.gcount())) co_yield std::span<const char>(buf.data(), n);
      }
    }
    co_yield std::span<const char>(crlf);
  }
  auto end = closing(body);
  co_yield std::span<const char>(end);
}

}  // namespace cbot::http
