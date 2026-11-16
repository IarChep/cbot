import std;
import cbot.http.multipart;
import cbot.testing;

using namespace cbot::http;

std::string concat(const multipart_body& b) {
  std::string all;
  for (auto c : chunks(b)) all.append(c.data(), c.size());
  return all;
}

int main() {
  {
    multipart_body b{"b", {part{"chat_id", "", "", std::string("1")},
                           part{"photo", "a.txt", "text/plain", std::string("abc")}}};
    auto all = concat(b);
    expect(all ==
               "--b\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n1\r\n"
               "--b\r\nContent-Disposition: form-data; name=\"photo\"; filename=\"a.txt\"\r\n"
               "Content-Type: text/plain\r\n\r\nabc\r\n"
               "--b--\r\n",
           "exact_bytes");
    expect(b.content_length() == all.size(), "length_matches");
    expect(b.content_type() == "multipart/form-data; boundary=b", "content_type");
  }
  {
    auto path = std::filesystem::temp_directory_path() / "cbot_multipart_test.bin";
    {
      std::ofstream f(path, std::ios::binary);
      std::string data(200000, 'x');
      f.write(data.data(), std::streamsize(data.size()));
    }
    auto b = make_multipart({part{"document", "big.bin", "", path}});
    std::uint64_t total = 0;
    bool small = true;
    for (auto c : chunks(b)) {
      total += c.size();
      small = small && c.size() <= 65536;
    }
    expect(total == b.content_length(), "file_streamed: total == content_length");
    expect(small, "file_streamed: chunks <= 64 KiB");
    expect(b.boundary.size() == 32, "random boundary length");
    std::filesystem::remove(path);
  }
  {
    // user-controlled names must not break out of the header
    multipart_body b{"b", {part{"f", "evil\"\r\nX-Injected: 1.txt", "", std::string("z")}}};
    auto all = concat(b);
    expect(!all.contains("\r\nX-Injected"), "header injection stripped");
    expect(b.content_length() == all.size(), "length with escaping");
  }
  return finish();
}
