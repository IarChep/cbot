#!/bin/bash
# Compile-time probe for user-facing modules (spec 1.7): compiles lib/tools/probes/<name>.cppm against
# the already built bot tree and reports time, overload-resolution time and what landed in the object.
#   lib/tools/compile_probe.sh reply            # one probe
#   lib/tools/compile_probe.sh                  # all probes
#   lib/tools/compile_probe.sh type:tg::chat    # ad-hoc: cost of moving one type (for bisecting slow types)
# Needs bot/build/<preset> built first (default preset: schannel; override with PRESET=...).
set -u
here=$(cd "$(dirname "$0")" && pwd)
build="$here/../../bot/build/${PRESET:-schannel}"
out=$(mktemp -d)
cd "$build" || { echo "build the bot first: (cd bot && cmake --preset ${PRESET:-schannel} && cmake --build --preset ${PRESET:-schannel})"; exit 2; }
# same flags as the bot's handler modules, minus dependency/output options
flags=$(ninja -t commands cbot_app | grep -m1 -- '-fmodule-mapper=' | sed 's/^[^ ]* //; s/ -MD.*//')
prelude=$(find . -name 'cbot.prelude.gcm' | head -1)
[ $# -eq 0 ] && set -- $(ls "$here/probes" | sed 's/\.cppm$//')
for name in "$@"; do
  src="$here/probes/$name.cppm"
  if [[ $name == type:* ]]; then  # generated probe: move-construct the given type
    type=${name#type:}
    name=$(echo -n "$type" | tr -c 'A-Za-z0-9' '_')
    src="$out/$name.cppm"
    printf 'export module probe.%s;\nimport cbot.prelude;\nusing namespace cbot::prelude;\nexport %s probe(%s a) { %s b = std::move(a); return b; }\n' "$name" "$type" "$type" "$type" > "$src"
  fi
  printf '$root .\nprobe.%s %s/%s.gcm\ncbot.prelude %s\n' "$name" "$out" "$name" "$prelude" > "$out/$name.modmap"
  start=$(date +%s)
  eval g++ $flags -fmodules-ts -fmodule-mapper="$out/$name.modmap" -x c++ -ftime-report -o "$out/$name.obj" -c "$src" 2> "$out/$name.time"
  rc=$?
  [ $rc -ne 0 ] && { echo "$name: compile failed"; grep -m5 error "$out/$name.time"; continue; }
  fns=$(nm -C "$out/$name.obj" | grep -i ' [tw] ' | grep -v 'text\$')
  printf '%-10s wall=%4ss overload=%6ss cbot_fn=%5s json_fn=%5s obj=%sMB\n' "$name" "$(( $(date +%s) - start ))" \
    "$(grep 'overload resolution' "$out/$name.time" | awk '{print $4}')" \
    "$(echo "$fns" | grep -c 'cbot::')" "$(echo "$fns" | grep -c 'json.*detail')" \
    "$(( $(stat -c%s "$out/$name.obj") / 1048576 ))"
done
rm -rf "$out"
