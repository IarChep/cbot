# Benchmarks: built on demand (not part of ALL, not in ctest). Run in the openssl-release preset.
add_executable(bench_dispatch EXCLUDE_FROM_ALL bench_dispatch.cpp)
target_link_libraries(bench_dispatch PRIVATE cbot_lib)
cbot_warnings(bench_dispatch)
add_executable(bench_task EXCLUDE_FROM_ALL bench_task.cpp)
target_link_libraries(bench_task PRIVATE cbot_lib)
cbot_warnings(bench_task)
