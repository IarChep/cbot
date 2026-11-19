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
