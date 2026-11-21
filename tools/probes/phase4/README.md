# Phase 4 probes (2026-11-19, GCC 16.2.1, Linux)

Evidence for `docs/superpowers/specs/2026-11-19-cbot-phase4-design.md`. Re-run before relying on a result.

C++ feature probes (each is one file):

    g++ -std=c++26 -freflection [-fcontracts] -fsyntax-only <file>.cpp

`exec.cpp` and `hazard.cpp` are expected to FAIL (std::execution and <hazard_pointer> are not in libstdc++ 16).
`cls2.cpp` is expected to FAIL with the readable message — it demonstrates consteval diagnostics.

Reflection dispatch across a C++ module boundary (annotated class in a module, coroutine members in an
implementation unit, dispatch generated in main.cpp):

    cmake -S modprobe -B /tmp/modprobe -G Ninja -DCMAKE_CXX_COMPILER=g++ && cmake --build /tmp/modprobe && /tmp/modprobe/mp

Telegram callback_data acceptance (sends messages! needs bot/config.json with a token and a chat id):

    python3 -I cbtest.py <chat_id>      # what sendMessage accepts / echoes; log of the 2026-11-19 run: cbtest-2026-11-19.log
    python3 -I presstest.py <chat_id>   # press each of 6 buttons; prints whether the bytes came back exactly

Module discovery by namespace scan (spec C.8) and contracts on functions exported from a C++ module (spec I.7):

    cmake -S nsprobe -B /tmp/nsprobe -G Ninja -DCMAKE_CXX_COMPILER=g++ && cmake --build /tmp/nsprobe && /tmp/nsprobe/nsp
    cmake -S ctrmod  -B /tmp/ctrmod  -G Ninja -DCMAKE_CXX_COMPILER=g++ && cmake --build /tmp/ctrmod  && /tmp/ctrmod/cm

`copyable.cpp` — std::copyable_function (spec C.6). `ctor.cpp` also shows that reflection does NOT see lambda captures.

Sanitizer baseline of the phase-3 code (spec H.1): `sanitizer-baseline-2026-11-19/` (ctest logs of ASan+UBSan and TSan).
Rebuild them with the `openssl-asan` / `openssl-tsan` presets after plan 4a task 1; they need ~3.5 GB each,
so build under `CBOT_BUILD_ROOT=/mnt/pmb/cbot-build`, not on `/`.

Offline config check without touching Telegram: `unshare -rn bot/build/openssl/cbot <config with token "0:fake">`.

`ctrtmpl/` — GCC 16.2 drops `pre()` on templates across a module import (2026-11-21): the check of a
function template or of a class template's member is not evaluated in the importer, while
`contract_assert` in the body is. So templates in module interfaces check with `contract_assert`.

    cd ctrtmpl && g++ -std=c++26 -fmodules -fcontracts -fcontract-evaluation-semantic=enforce -c m.cppm -o /tmp/ct_m.o && \
      g++ -std=c++26 -fmodules -fcontracts -fcontract-evaluation-semantic=enforce main.cpp /tmp/ct_m.o -o /tmp/ct && \
      (/tmp/ct a; echo "pre on template: $?"; /tmp/ct a b; echo "contract_assert: $?"; /tmp/ct; echo "pre on plain: $?"); rm -rf gcm.cache
