#!/bin/sh
# cmake --build that survives ninja 1.13.2's dyndep assertion with C++ modules
# ("Plan::RefreshDyndepDependents ... Assertion `edge && !edge->outputs_ready()' failed"): it shows
# up after an edit of a module interface; configuring again and rebuilding gets past it.
#   tools/build.sh <preset> [cmake --build args...]     e.g. tools/build.sh openssl -j12 --target test_modules
preset=$1
shift
cd "$(dirname "$0")/.." || exit 1
for attempt in 1 2 3; do
  out=$(cmake --build --preset "$preset" "$@" 2>&1)
  rc=$?
  if printf '%s' "$out" | grep -q 'RefreshDyndepDependents'; then
    cmake --preset "$preset" >/dev/null 2>&1
    continue
  fi
  printf '%s\n' "$out"
  exit $rc
done
printf '%s\n' "$out"
exit 1
