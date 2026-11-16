# Language level, global flags and the `std` module target (cbot_std).
include_guard(GLOBAL)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES ON)

add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-freflection>)
# coroutine symmetric transfer must compile to a tail call or deep co_await chains overflow the stack;
# GCC only does that with sibling-call optimisation, which -O0 lacks
add_compile_options($<$<CONFIG:Debug>:-Og> -foptimize-sibling-calls)

cbot_has(_cbot_mingw mingw)
if(_cbot_mingw)
  # static runtime: several foreign libstdc++-6.dll copies live on PATH here (0xc0000139 otherwise)
  add_link_options(-static)
endif()

# --- module std, built from the sources libstdc++ ships (CMake's import std is still gated) ---
execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libstdc++.modules.json
                OUTPUT_VARIABLE _modules_json OUTPUT_STRIP_TRAILING_WHITESPACE)
file(READ "${_modules_json}" _modules_json_text)
string(JSON _std_rel GET "${_modules_json_text}" modules 0 source-path)
cmake_path(GET _modules_json PARENT_PATH _modules_json_dir)
cmake_path(ABSOLUTE_PATH _std_rel BASE_DIRECTORY "${_modules_json_dir}" NORMALIZE OUTPUT_VARIABLE CBOT_STD_CC)
cmake_path(GET CBOT_STD_CC PARENT_PATH _std_dir)

add_library(cbot_std STATIC)
target_sources(cbot_std PUBLIC FILE_SET CXX_MODULES BASE_DIRS "${_std_dir}" FILES "${CBOT_STD_CC}")
# stdc++exp: std::print terminal support and std::stacktrace on this toolchain
target_link_libraries(cbot_std PUBLIC stdc++exp)
if(_cbot_mingw)
  # shortcut: GCC 16 modules on MinGW emit std::format's local constant __replace_rep as a strong
  # symbol in every TU (identical copies) -> duplicate definitions; drop once GCC fixes COMDAT emission
  target_link_options(cbot_std PUBLIC -Wl,--allow-multiple-definition)
endif()
