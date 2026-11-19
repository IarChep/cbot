#!/bin/sh
# Fails (exit 1, prints file:line) when library code owns memory or C handles by hand:
#   - a `new T` expression or a `delete` expression (`= delete` declarations are fine)
#   - a variable or member of a raw C-handle pointer type (PGconn*, sqlite3*, SSL*, ...);
#     parameters are borrows and are fine
# Comments are ignored. A justified exception carries `// ownership: <why>` on the same line.
set -eu
cd "$(dirname "$0")/../src"
handles='PGconn|PGresult|sqlite3|sqlite3_stmt|SSL|SSL_CTX|BIO|MYSQL|MYSQL_RES|WOLFSSL|WOLFSSL_CTX'
out=$(find . -name '*.cpp' -o -name '*.cppm' -o -name '*.h' | sort | while read -r f; do
  awk -v f="$f" -v handles="$handles" '
    /\/\/ ownership:/ { next }
    {
      line = $0
      gsub(/"([^"\\]|\\.)*"/, "\"\"", line)                  # drop string literals
      sub(/\/\/.*/, "", line)                                   # drop line comments
      if (line ~ /(^|[^A-Za-z0-9_])new[ \t]+[A-Za-z_:]/) { print f ":" NR ": raw new: " $0; next }
      if (line ~ /(^|[^A-Za-z0-9_])delete([ \t]|\[|\()/ && line !~ /=[ \t]*delete/ && line !~ /operator[ \t]+delete/) {
        print f ":" NR ": raw delete: " $0; next
      }
      if (line ~ "(^|[^A-Za-z0-9_])(" handles ")[ \t]*\\*[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*(;|=|\\{)") {
        print f ":" NR ": raw C handle (wrap in std::unique_ptr with a deleter): " $0
      }
    }' "$f"
done)
if [ -n "$out" ]; then
  printf '%s\n' "$out"
  exit 1
fi
echo "ownership check: clean"
