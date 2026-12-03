module cbot.storage.sql;
import std;
import cbot.error;
import cbot.core;
import cbot.storage;

namespace cbot::storage {

std::string rewrite_placeholders(std::string_view sql, const sql_dialect& d) {
  if (d.placeholders != sql_dialect::placeholder_style::dollar) return std::string(sql);
  std::string out;
  out.reserve(sql.size() + 8);
  int n = 0;
  char quote = 0;
  for (char ch : sql) {
    if (quote) {
      if (ch == quote) quote = 0;
      out += ch;
    } else if (ch == '\'' || ch == '"') {
      quote = ch;
      out += ch;
    } else if (ch == '?') {
      out += '$';
      out += std::to_string(++n);
    } else {
      out += ch;
    }
  }
  return out;
}

task<void> sql_tx::transaction(std::move_only_function<task<void>(sql_tx&)>) {
  throw storage_error(storage_errc::invalid, "nested transactions are not supported");
  co_return;
}

task<std::vector<sql_result>> run_statements(sql_tx& tx, std::vector<sql_statement> statements) {
  std::vector<sql_result> out;
  out.reserve(statements.size());
  for (std::size_t i = 0; i < statements.size(); ++i) {
    std::exception_ptr failed;
    try {
      out.push_back(co_await tx.query(std::move(statements[i].sql), std::move(statements[i].params)));
    } catch (const storage_error& e) {
      failed = std::make_exception_ptr(storage_error(e.code(), std::format("statement {}: {}", i + 1, e.what())));
    }
    if (failed) std::rethrow_exception(failed);
  }
  co_return out;
}

task<void> tx_engine::transaction(tx_body body) { co_await body(*tx_); }

}  // namespace cbot::storage
