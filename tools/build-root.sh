#!/bin/sh
# Put a preset's build directory outside the source disk: links <lib|bot>/build/<preset> to
# $CBOT_BUILD_ROOT/<lib|bot>/<preset>, then the normal presets work unchanged.
#   CBOT_BUILD_ROOT=/mnt/pmb/cbot-build lib/tools/build-root.sh lib openssl-asan
#   cd lib && cmake --preset openssl-asan && cmake --build --preset openssl-asan -j4 && ctest --preset openssl-asan
set -eu
[ $# -eq 2 ] || { echo "usage: CBOT_BUILD_ROOT=<dir> $0 <lib|bot> <preset>" >&2; exit 2; }
: "${CBOT_BUILD_ROOT:?set CBOT_BUILD_ROOT to a directory on a disk with space (e.g. /mnt/pmb/cbot-build)}"
repo=$(cd "$(dirname "$0")/../.." && pwd)
src="$repo/$1/build/$2"
dst="$CBOT_BUILD_ROOT/$1/$2"
mkdir -p "$dst" "$repo/$1/build"
if [ -L "$src" ]; then
  [ "$(readlink "$src")" = "$dst" ] || { echo "$src already links to $(readlink "$src")" >&2; exit 1; }
elif [ -e "$src" ]; then
  echo "$src exists and is not a link; remove it first" >&2; exit 1
else
  ln -s "$dst" "$src"
fi
echo "$src -> $dst"
