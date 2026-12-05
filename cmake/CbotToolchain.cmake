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

# --- safety knobs (spec phase 4, parts H and I.7); presets only toggle these cache variables ---
# Contracts: pre/post/contract_assert. Same flags for every C++ target, std module included, so BMIs match.
set(CBOT_CONTRACTS enforce CACHE STRING "Contract evaluation semantic: enforce | observe | ignore | off")
set_property(CACHE CBOT_CONTRACTS PROPERTY STRINGS enforce observe ignore off)
if(NOT CBOT_CONTRACTS STREQUAL "off")
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fcontracts>
                      $<$<COMPILE_LANGUAGE:CXX>:-fcontract-evaluation-semantic=${CBOT_CONTRACTS}>)
endif()
# Live coroutine frame counter (cbot::live_frames); off in release builds. Passed to the code as a
# constant of the generated module cbot.core.build_config (lib/CMakeLists.txt), never as a -D: a -D on
# module interfaces or on the std module makes GCC 16 reject the std BMI ("import std has CRC mismatch",
# seen 2026-11-19).
option(CBOT_COUNT_FRAMES "Count live coroutine frames (debug aid, see cbot::live_frames)" ON)
# Link-time optimization of cbot and of every target of the project that includes this file (a bot):
# GCC then inlines across translation units, the functions defined in implementation files included.
# Off by default: measured 2026-12-05 (plan 4d journal) it is up to 15 % on core micro-operations,
# about 0 on a whole update, and a few rows got slower; the release build takes longer to link.
option(CBOT_LTO "Link-time optimization (-flto) of cbot and the project using it" OFF)
if(CBOT_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _cbot_ipo OUTPUT _cbot_ipo_why LANGUAGES CXX)
  if(NOT _cbot_ipo)
    message(FATAL_ERROR "CBOT_LTO: this compiler or linker has no LTO: ${_cbot_ipo_why}")
  endif()
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()
# Warnings for cbot's own targets only (not deps/, not the std module): cbot_warnings(<target>).
option(CBOT_WERROR "Treat warnings in cbot's own code as errors" OFF)
# -Wno-missing-field-initializers: designated initializers that leave optional fields at their defaults
# ({.chat_id = id, .text = t} on Bot API types with dozens of fields) are the codebase's idiom; GCC 16
# flags each one (466 hits at 54 sites, 2026-11-19), and spelling every field out would hurt readability.
set(CBOT_WARNING_FLAGS -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-align
                       -Woverloaded-virtual -Wnull-dereference -Wformat=2 -Wimplicit-fallthrough
                       -Wno-missing-field-initializers)
function(cbot_warnings target)
  target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${CBOT_WARNING_FLAGS}>
                                           $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<BOOL:${CBOT_WERROR}>>:-Werror>)
endfunction()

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
