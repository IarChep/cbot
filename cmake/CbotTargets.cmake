# Declarative helpers: add files/libs to a target only when the given tags hold.
#
#   cbot_add(cbot_lib WHEN windows
#            MODULES src/net/win/iocp.cppm          # C++ module interface units
#            SOURCES src/net/win/loop_iocp.cpp      # implementation units / plain sources
#            LIBS    ws2_32 mswsock                 # linked PUBLIC (INTERFACE for interface targets)
#            DEFINES SOME_MACRO=1)                  # compile definitions, same visibility
#
#   cbot_test(test_tls LABELS network)              # tests/test_tls.cpp + ctest entry
#   cbot_test(test_storage WHEN sqlite)
#   cbot_test(test_png LIBS cbot_app)             # extra libraries
include_guard(GLOBAL)

function(_cbot_visibility target out)
  get_target_property(type ${target} TYPE)
  if(type STREQUAL "INTERFACE_LIBRARY")
    set(${out} INTERFACE PARENT_SCOPE)
  else()
    set(${out} PUBLIC PARENT_SCOPE)
  endif()
endfunction()

function(cbot_add target)
  cmake_parse_arguments(A "" "" "WHEN;MODULES;SOURCES;LIBS;DEFINES" ${ARGN})
  cbot_has(ok ${A_WHEN})
  if(NOT ok)
    return()
  endif()
  _cbot_visibility(${target} vis)
  if(A_MODULES)
    target_sources(${target} PUBLIC FILE_SET CXX_MODULES FILES ${A_MODULES})
  endif()
  if(A_SOURCES)
    target_sources(${target} PRIVATE ${A_SOURCES})
  endif()
  if(A_LIBS)
    target_link_libraries(${target} ${vis} ${A_LIBS})
  endif()
  if(A_DEFINES)
    target_compile_definitions(${target} ${vis} ${A_DEFINES})
  endif()
endfunction()

# SHARDS: also registers <name>_n4, the same binary with CBOT_TEST_THREADS=4 (label "shards").
# CHAOS: also registers <name>_chaos1..3 with CBOT_TEST_SHUFFLE=1..3 (label "chaos"): each loop turn
#   runs its ready coroutines in a seeded random order. Debug builds only (CBOT_COUNT_FRAMES).
# ENV: extra environment for the test, e.g. ENV CBOT_TEST_DEEP=2000.
function(cbot_test name)
  cmake_parse_arguments(T "SHARDS;CHAOS" "" "WHEN;LABELS;LIBS;ENV" ${ARGN})
  cbot_has(ok ${T_WHEN})
  if(NOT ok)
    return()
  endif()
  add_executable(${name} tests/${name}.cpp)
  target_link_libraries(${name} PRIVATE cbot_testing ${T_LIBS})
  cbot_warnings(${name})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" LABELS "${T_LABELS}")
  if(T_ENV)
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${T_ENV}")
  endif()
  if(T_SHARDS)
    add_test(NAME ${name}_n4 COMMAND ${name})
    set_tests_properties(${name}_n4 PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                         LABELS "${T_LABELS};shards" ENVIRONMENT "CBOT_TEST_THREADS=4;${T_ENV}")
  endif()
  if(T_CHAOS AND CBOT_COUNT_FRAMES)
    foreach(seed 1 2 3)
      add_test(NAME ${name}_chaos${seed} COMMAND ${name})
      set_tests_properties(${name}_chaos${seed} PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                           LABELS "${T_LABELS};chaos" ENVIRONMENT "CBOT_TEST_SHUFFLE=${seed};${T_ENV}")
    endforeach()
  endif()
endfunction()

# cbot_compile_fail(<name> EXPECT <regex> [WHEN <tags>...]): tests/compile_fail/<name>.cpp must not
# compile, and the compiler must say <regex>. The target is EXCLUDE_FROM_ALL; the ctest entry builds
# it (label "compile_fail"; one at a time: two ninjas must not share a build directory).
function(cbot_compile_fail name)
  cmake_parse_arguments(F "" "" "EXPECT;WHEN" ${ARGN})
  cbot_has(ok ${F_WHEN})
  if(NOT ok)
    return()
  endif()
  add_executable(${name} EXCLUDE_FROM_ALL tests/compile_fail/${name}.cpp)
  target_link_libraries(${name} PRIVATE cbot_lib)
  add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${name})
  set_tests_properties(${name} PROPERTIES PASS_REGULAR_EXPRESSION "${F_EXPECT}" LABELS compile_fail
                       RESOURCE_LOCK cbot_build_dir ENVIRONMENT "LC_ALL=C")
endfunction()

# cbot_find(<var> WHEN <tags>... NAMES <names>...): find_library(REQUIRED) only when the tags hold.
function(cbot_find var)
  cmake_parse_arguments(F "" "" "WHEN;NAMES" ${ARGN})
  cbot_has(ok ${F_WHEN})
  if(ok)
    find_library(${var} NAMES ${F_NAMES} REQUIRED)
  endif()
endfunction()
