# Plan 4e probes (2026-12-05, GCC 16.2.1)

P1 — `method_ref.cpp`: a member function pointer is not `shard_transferable`; a struct holding one and
marked `[[=cbot::shard_safe{}]]` is, and `on_shard` carries it from shard 1 to shard 0, where the method
runs on the owner's thread (the basis of `remote<S>::call(&S::f, args...)`, plan decision 4).

    cd lib && cmake --build --preset openssl --target probe_4e_method_ref && build/openssl/probe_4e_method_ref
    # on_shard(0) with a shard_safe method_ref: result 5, ran on the owner's thread: true

P2 — `tlvar/`: `template <class S> inline thread_local S* t_service` with module linkage (not exported)
in module `a`, read by an exported inline template of `a` and by one of module `b` that imports `a`:
each thread has its own slot, and at -O2 nothing is called (no getter, no TLS wrapper `_ZTW`) — the
basis of `cbot::service<S>()` (plan decision 5).

    cd tlvar && g++ -std=c++26 -fmodules -O2 -c a.cppm -o /tmp/p2_a.o && g++ -std=c++26 -fmodules -O2 -c b.cppm -o /tmp/p2_b.o && \
      g++ -std=c++26 -fmodules -O2 main.cpp /tmp/p2_a.o /tmp/p2_b.o -o /tmp/p2 && /tmp/p2; rm -rf gcm.cache
    # same thread sees it: 1, other thread sees none: 1, cleared: 1
    objdump -d --no-show-raw-insn -C /tmp/p2 | grep -cE 'call.*(service_ptr|has_service|_ZTW)'   # 0
