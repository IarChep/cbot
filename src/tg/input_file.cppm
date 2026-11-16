export module cbot.tg.input_file;
import std;
import cbot.http.message;

// Hand-written pieces the generated Bot API types build on.
export namespace cbot::tg {

using chat_id_t = std::variant<std::int64_t, std::string>;  // numeric id or "@channelusername"

// Collects local files while parameters are serialized (see api::call).
struct upload_collector {
  std::vector<http::part> files;
};
void begin_upload(upload_collector& c);
void end_upload();

// A file to send: an existing file_id, an HTTP URL Telegram fetches itself, a local path, or bytes.
// Local paths and bytes make the request multipart automatically.
struct input_file {
  struct bytes_t {
    std::string data;
    std::string filename;
  };
  std::variant<std::monostate, std::string, std::filesystem::path, bytes_t> src;

  static input_file from_id(std::string file_id) { return {std::move(file_id)}; }
  static input_file from_url(std::string url) { return {std::move(url)}; }
  static input_file from_path(std::filesystem::path p) { return {std::move(p)}; }
  static input_file from_bytes(std::string data, std::string filename) {
    return {bytes_t{std::move(data), std::move(filename)}};
  }

  // JSON value: the id / URL as is; a local file registers itself with the upload in progress
  // and becomes "attach://<name>".
  std::string to_json() const;
};

}  // namespace cbot::tg

namespace cbot::tg {

namespace {
thread_local upload_collector* t_upload = nullptr;
}

void begin_upload(upload_collector& c) { t_upload = &c; }
void end_upload() { t_upload = nullptr; }

std::string input_file::to_json() const {
  if (auto* s = std::get_if<std::string>(&src)) return *s;
  if (std::holds_alternative<std::monostate>(src)) throw std::invalid_argument("input_file is empty");
  if (!t_upload) throw std::logic_error("local input_file serialized outside an API call");
  auto name = std::format("file{}", t_upload->files.size());
  if (auto* p = std::get_if<std::filesystem::path>(&src)) {
    t_upload->files.push_back(http::part{name, p->filename().string(), "", *p});
  } else {
    auto& b = std::get<bytes_t>(src);
    t_upload->files.push_back(http::part{name, b.filename.empty() ? name : b.filename, "", b.data});
  }
  return "attach://" + name;
}

}  // namespace cbot::tg
