# One short bot per feature of cbot, and a showcase made of their modules (README.md).
#   cbot_example(<name> [NO_SOURCES] [LIBS <targets>...])
# <name>/<name>.cppm (module examples.<name>), <name>/<name>.cpp (its coroutine bodies; not with
# NO_SOURCES), <name>/main.cpp -> example_<name>, <name>/test_<name>.cpp -> test_example_<name>, run
# by ctest on one shard and on four (_n4), label "examples".
function(cbot_example name)
  cmake_parse_arguments(E "NO_SOURCES" "" "LIBS" ${ARGN})
  set(dir ${CMAKE_CURRENT_SOURCE_DIR}/${name})
  add_library(example_${name}_mod STATIC)
  if(E_NO_SOURCES)
    cbot_add(example_${name}_mod MODULES ${dir}/${name}.cppm LIBS cbot_lib ${E_LIBS})
  else()
    cbot_add(example_${name}_mod MODULES ${dir}/${name}.cppm SOURCES ${dir}/${name}.cpp LIBS cbot_lib ${E_LIBS})
  endif()
  # The bots themselves are built on request (cmake --build ... --target example_<name>): with debug
  # info each is ~300 MB (more under sanitizers), and ctest needs only their tests.
  add_executable(example_${name} EXCLUDE_FROM_ALL ${dir}/main.cpp)
  target_link_libraries(example_${name} PRIVATE example_${name}_mod)
  add_executable(test_example_${name} ${dir}/test_${name}.cpp)
  target_link_libraries(test_example_${name} PRIVATE example_${name}_mod cbot_testing)
  foreach(t example_${name}_mod example_${name} test_example_${name})
    cbot_warnings(${t})
    # GCC 16 with -fsanitize: a false -Wuninitialized in the generated contract handler (bots built on cbot need the same)
    if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=")
      target_compile_options(${t} PRIVATE -Wno-error=uninitialized)
    endif()
  endforeach()
  add_test(NAME test_example_${name} COMMAND test_example_${name})
  set_tests_properties(test_example_${name} PROPERTIES WORKING_DIRECTORY ${dir} LABELS examples)
  add_test(NAME test_example_${name}_n4 COMMAND test_example_${name})
  set_tests_properties(test_example_${name}_n4 PROPERTIES WORKING_DIRECTORY ${dir} LABELS "examples;shards"
                       ENVIRONMENT "CBOT_TEST_THREADS=4")
endfunction()

cbot_example(hello NO_SOURCES)
set_target_properties(example_hello PROPERTIES EXCLUDE_FROM_ALL OFF)  # example_hello_no_token runs it
cbot_example(dialogs)
cbot_example(buttons)
cbot_example(states)
cbot_example(storage)
cbot_example(jobs)
cbot_example(services)
cbot_example(guards)
cbot_example(texts NO_SOURCES)

# The showcase: every example's module in one bot, plus a menu.
cbot_example(showcase LIBS example_hello_mod example_dialogs_mod example_buttons_mod example_states_mod
             example_storage_mod example_jobs_mod example_services_mod example_guards_mod example_texts_mod)

# Without a token and a config file the bot says what is missing and exits 1.
add_test(NAME example_hello_no_token COMMAND env -u CBOT_TOKEN $<TARGET_FILE:example_hello>)
set_tests_properties(example_hello_no_token PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                     LABELS examples PASS_REGULAR_EXPRESSION "CBOT_TOKEN")
