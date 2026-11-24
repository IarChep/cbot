module cbot.storage;
import std;
import cbot.error;
import cbot.core;

namespace cbot::storage {

std::uint64_t next_version(std::uint64_t old) noexcept {
  auto now = std::uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  return std::max(old + 1, now);
}

task<std::vector<std::optional<std::string>>> kv_store::get_many(std::vector<std::string> keys, kv_opts o) {
  std::vector<std::optional<std::string>> out;
  out.reserve(keys.size());
  for (auto& k : keys) out.push_back(co_await get(std::move(k), o));
  co_return out;
}

task<void> kv_store::set_many(std::vector<std::pair<std::string, std::string>> items, std::chrono::seconds ttl, kv_opts o) {
  for (auto& [k, v] : items) co_await set(std::move(k), std::move(v), ttl, o);
}

task<std::optional<versioned>> kv_store::get_versioned(std::string, kv_opts) {
  throw storage_error("this store does not support versions (get_versioned / compare_and_set)");
  co_return std::nullopt;
}

task<bool> kv_store::compare_and_set(std::string, std::uint64_t, std::string, std::chrono::seconds, kv_opts) {
  throw storage_error("this store does not support compare_and_set");
  co_return false;
}

task<std::vector<sql_result>> run_statements(sql_database& db, std::vector<sql_statement> statements) {
  std::vector<sql_result> out;
  out.reserve(statements.size());
  for (std::size_t i = 0; i < statements.size(); ++i) {
    std::exception_ptr failed;
    try {
      out.push_back(co_await db.query(std::move(statements[i].sql), std::move(statements[i].params)));
    } catch (const storage_error& e) {
      failed = std::make_exception_ptr(storage_error(std::format("statement {}: {}", i + 1, e.what())));
    }
    if (failed) std::rethrow_exception(failed);
  }
  co_return out;
}

task<std::vector<sql_result>> sql_database::pipeline(std::vector<sql_statement> statements) {
  std::vector<sql_result> out;
  co_await transaction([&](sql_database& tx) -> task<void> { out = co_await run_statements(tx, std::move(statements)); });
  co_return out;
}

}  // namespace cbot::storage
