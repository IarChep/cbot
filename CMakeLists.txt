# cbot — the library: event loop, sockets, TLS, HTTP, JSON, Telegram Bot API, storage, router.
# Builds and tests on its own; a bot uses it via add_subdirectory(<path to cbot>).
cmake_minimum_required(VERSION 4.0)
project(cbot_lib LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CbotProject)    # options, tags, cbot_add()/cbot_test(), toolchain, cbot_std
add_subdirectory(deps)  # yyjson (a submodule); wolfSSL from CBOT_WOLFSSL_SOURCE when chosen
include(CbotTls)        # cbot_tls_deps for the selected backend
cbot_summary()

option(CBOT_BUILD_TESTS "Build the library's tests" ${PROJECT_IS_TOP_LEVEL})

# --- library ---
add_library(cbot_lib STATIC)
target_link_libraries(cbot_lib PUBLIC cbot_std cbot_tls_deps yyjson)
cbot_warnings(cbot_lib)
# Build switches as constants of a generated module (cbot.core.build_config): the frame counter of
# CBOT_COUNT_FRAMES is compiled into the inline frame allocation, and out of it in release builds.
if(CBOT_COUNT_FRAMES)
  set(CBOT_COUNT_FRAMES_VALUE true)
else()
  set(CBOT_COUNT_FRAMES_VALUE false)
endif()
configure_file(src/core/build_config.cppm.in ${CMAKE_CURRENT_BINARY_DIR}/generated/build_config.cppm @ONLY)
target_sources(cbot_lib PUBLIC FILE_SET cbot_generated TYPE CXX_MODULES BASE_DIRS ${CMAKE_CURRENT_BINARY_DIR}/generated
               FILES ${CMAKE_CURRENT_BINARY_DIR}/generated/build_config.cppm)
if(CBOT_COUNT_FRAMES)
  # debug builds: CBOT_TEST_SHUFFLE shuffles the ready queue (cbot_test ... CHAOS)
  set_source_files_properties(src/core/loop.cpp PROPERTIES COMPILE_DEFINITIONS CBOT_CHAOS)
endif()

# GCC 16 + -fsanitize=thread warns -Wuninitialized inside the compiler-generated contract handler
# (`<built-in>: __tu_has_violation`, no user code) in these files only: kept as a warning, not an error.
set_source_files_properties(src/testing/fake_bot.cpp tests/test_services.cpp PROPERTIES COMPILE_OPTIONS -Wno-error=uninitialized)

cbot_add(cbot_lib
  MODULES src/core/error.cppm
          src/core/boxed.cppm
          src/core/log.cppm
          src/core/task.cppm
          src/core/loop.cppm
          src/core/sync.cppm
          src/core/scope.cppm
          src/core/gen.cppm
          src/core/callback.cppm
          src/core/shard.cppm
          src/core/core.cppm
          src/net/socket.cppm
          src/http/message.cppm
          src/http/multipart.cppm
          src/http/client.cppm
          src/http/server.cppm
          src/tls/config.cppm
          src/tls/tls.cppm
          src/json/json.cppm
          src/button/bignum.cppm
          src/button/text.cppm
          src/button/annotations.cppm
          src/button/schema.cppm
          src/button/hmac.cppm
          src/button/codec.cppm
          src/tg/input_file.cppm
          src/tg/gen/types.cppm
          src/tg/gen/methods.cppm
          src/tg/sent_message.cppm
          src/tg/gen/api_methods.cppm
          src/tg/keyboard.cppm
          src/tg/api_core.cppm
          src/tg/api.cppm
          src/tg/updates.cppm
          src/storage/storage.cppm
          src/storage/pool.cppm
          src/storage/sql.cppm
          src/storage/records.cppm
          src/storage/sql_records.cppm
          src/storage/roles.cppm
          src/storage/collection.cppm
          src/storage/database.cppm
          src/storage/providers/memory.cppm
          src/storage/providers/redis.cppm
          src/storage/providers/tiered.cppm
          src/storage/providers/builtin.cppm
          src/bot/context.cppm
          src/bot/handler.cppm
          src/bot/router.cppm
          src/modules/annotations.cppm
          src/modules/rules.cppm
          src/modules/scan.cppm
          src/modules/inject.cppm
          src/modules/tables.cppm
          src/bot/dispatcher.cppm
          src/testing/fake_bot.cppm
          src/testing/harness.cppm
          src/testing/storage_checks.cppm
          src/manager/entity.cppm
          src/manager/sieve.cppm
          src/manager/manager.cppm
          src/bot/queue.cppm
          src/bot/dedup.cppm
          src/bot/filters.cppm
          src/bot/jobs.cppm
          src/bot/antiflood.cppm
          src/bot/i18n.cppm
          src/bot/update_info.cppm
          src/app/config_check.cppm
          src/app/config.cppm
          src/app/bot.cppm
          src/modules/app.cppm
          src/cbot.cppm
  SOURCES src/core/task.cpp
          src/core/loop.cpp
          src/core/scope.cpp
          src/core/gen.cpp
          src/core/shard.cpp
          src/http/message.cpp
          src/http/multipart.cpp
          src/http/client.cpp
          src/http/server.cpp
          src/tg/api.cpp
          src/tg/gen/methods.cpp
          src/tg/updates.cpp
          src/storage/storage.cpp
          src/storage/sql.cpp
          src/storage/sql_records.cpp
          src/storage/roles.cpp
          src/storage/collection.cpp
          src/storage/providers/builtin.cpp
          src/storage/providers/redis.cpp
          src/storage/providers/tiered.cpp
          src/storage/providers/memory.cpp
          src/storage/database.cpp
          src/bot/context.cpp
          src/bot/router.cpp
          src/bot/dispatcher.cpp
          src/testing/fake_bot.cpp
          src/testing/storage_checks.cpp
          src/manager/manager.cpp
          src/app/config.cpp
          src/app/bot.cpp
          src/bot/queue.cpp
          src/bot/filters.cpp
          src/bot/jobs.cpp
          src/bot/antiflood.cpp
          src/bot/i18n.cpp
          src/modules/inject.cpp)

cbot_add(cbot_lib WHEN windows
  MODULES src/core/win/iocp.cppm
  SOURCES src/core/win/loop_iocp.cpp src/net/win/socket_win.cpp
  LIBS    ws2_32 mswsock)
cbot_add(cbot_lib WHEN linux
  MODULES src/core/linux/epoll.cppm
  SOURCES src/core/linux/loop_epoll.cpp src/net/linux/socket_posix.cpp)

cbot_find(SQLITE3_LIB WHEN sqlite NAMES libsqlite3.a sqlite3)
cbot_add(cbot_lib WHEN sqlite
  MODULES src/storage/providers/sqlite.cppm
  SOURCES src/storage/providers/sqlite.cpp
  LIBS    ${SQLITE3_LIB}
  DEFINES CBOT_WITH_SQLITE)

# PostgreSQL through libpq. Windows: linked statically with its private dependencies (see libpq.pc). libpq needs the _shlib
# variants; the plain ones after them supply palloc/pfree (fe_memutils) that _shlib objects reference.
# Linux: the distro's shared libpq.so, which brings its own dependencies.
set(_pg_deps pq)
cbot_has(_pg_static postgres windows)
if(_pg_static)
  list(APPEND _pg_deps pgcommon_shlib pgport_shlib pgcommon pgport ssl crypto z zstd lz4 intl iconv)
endif()
foreach(_pg_dep IN LISTS _pg_deps)
  string(TOUPPER ${_pg_dep} _pg_var)
  cbot_find(PG_${_pg_var}_LIB WHEN postgres NAMES lib${_pg_dep}.a ${_pg_dep})
  list(APPEND _pg_libs ${PG_${_pg_var}_LIB})
endforeach()
# MinGW libpq.a carries its own pthread shim (CRITICAL_SECTION* mutexes). Statically it would replace
# winpthreads for the whole program (libstdc++ then crashes at startup), so give it private names.
cbot_has(_pg_mingw postgres mingw)
if(_pg_mingw)
  set(_pg_renamed ${CMAKE_CURRENT_BINARY_DIR}/libpq_cbot.a)
  set(_pg_syms)
  foreach(_s pthread_self pthread_getspecific pthread_setspecific pthread_mutex_init pthread_mutex_lock pthread_mutex_unlock)
    list(APPEND _pg_syms --redefine-sym ${_s}=pq_${_s})
  endforeach()
  execute_process(COMMAND ${CMAKE_OBJCOPY} ${_pg_syms} ${PG_PQ_LIB} ${_pg_renamed} COMMAND_ERROR_IS_FATAL ANY)
  list(TRANSFORM _pg_libs REPLACE "^${PG_PQ_LIB}$" ${_pg_renamed})
endif()
cbot_add(cbot_lib WHEN postgres
  MODULES src/storage/providers/postgres.cppm
  SOURCES src/storage/providers/postgres.cpp
  LIBS    ${_pg_libs}
  DEFINES CBOT_WITH_POSTGRES)
cbot_add(cbot_lib WHEN postgres windows LIBS secur32 wldap32 ws2_32 crypt32)

# MySQL / MariaDB through MariaDB Connector/C (its non-blocking API).
cbot_find(MARIADB_LIB WHEN mysql NAMES mariadb libmariadb)
find_path(MARIADB_INCLUDE mysql.h PATH_SUFFIXES mysql mariadb)
cbot_add(cbot_lib WHEN mysql
  MODULES src/storage/providers/mysql.cppm
  SOURCES src/storage/providers/mysql.cpp
  LIBS    ${MARIADB_LIB}
  DEFINES CBOT_WITH_MYSQL)
cbot_has(_with_mysql mysql)
if(_with_mysql)
  target_include_directories(cbot_lib PRIVATE ${MARIADB_INCLUDE})
endif()

cbot_add(cbot_lib WHEN tls:schannel MODULES src/tls/schannel.cppm)
cbot_add(cbot_lib WHEN tls:openssl  MODULES src/tls/openssl.cppm)
cbot_add(cbot_lib WHEN tls:mbedtls  MODULES src/tls/mbedtls.cppm)
cbot_add(cbot_lib WHEN tls:wolfssl  MODULES src/tls/wolfssl.cppm)

# --- test helpers (also used by bots' tests: `import cbot.testing;`) ---
add_library(cbot_testing STATIC EXCLUDE_FROM_ALL)
cbot_add(cbot_testing MODULES tests/testing.cppm tests/tg_fake.cppm tests/mod_fixture.cppm LIBS cbot_lib)
cbot_warnings(cbot_testing)

# --- examples: one short bot per feature and a showcase (examples/README.md) ---
option(CBOT_BUILD_EXAMPLES "Build lib/examples" ${PROJECT_IS_TOP_LEVEL})
if(CBOT_BUILD_EXAMPLES)
  enable_testing()
  add_subdirectory(examples)
endif()

# --- tests ---
if(CBOT_BUILD_TESTS)
  enable_testing()
  cbot_test(test_core)
  cbot_test(test_async CHAOS)
  cbot_test(test_core_time)
  cbot_test(test_scope CHAOS)
  cbot_test(test_conformance CHAOS)
  cbot_test(test_stopped CHAOS)
  cbot_test(test_sync CHAOS)
  cbot_test(test_gen CHAOS)
  cbot_test(test_callback CHAOS)
  cbot_test(test_services SHARDS CHAOS)
  cbot_test(test_entry)
  cbot_test(test_antiflood)
  cbot_test(test_jobs)
  cbot_test(test_shard CHAOS)
  cbot_test(test_transfer CHAOS)
  cbot_test(test_button)
  cbot_test(test_fuzz_smoke)
  cbot_test(test_modules)
  cbot_test(test_contracts)
  cbot_test(test_socket)
  cbot_test(test_http_message)
  cbot_test(test_multipart)
  cbot_test(test_http_client)
  cbot_test(test_http_server)
  cbot_test(test_json)
  cbot_test(test_tg_api)
  cbot_test(test_tg_media)
  cbot_test(test_tg_edit)
  cbot_test(test_tg_updates)
  cbot_test(test_tg_limits)
  cbot_test(test_storage_core CHAOS)
  cbot_test(test_storage CHAOS)
  cbot_test(test_database WHEN sqlite)
  cbot_test(test_collection WHEN sqlite)
  cbot_test(test_migrate_kv WHEN sqlite)
  cbot_test(test_manager SHARDS CHAOS)
  cbot_test(test_redis)
  cbot_test(test_postgres WHEN postgres LABELS postgres)
  cbot_test(test_mysql WHEN mysql LABELS mysql)
  cbot_test(test_routing SHARDS)
  cbot_test(test_handler SHARDS)
  cbot_test(test_bot SHARDS CHAOS)
  cbot_test(test_dialog SHARDS CHAOS)
  cbot_test(test_config)
  cbot_test(test_example WHEN sqlite SHARDS)
  cbot_test(test_bot_api SHARDS)
  cbot_test(test_queue)
  cbot_test(test_tools)
  cbot_test(test_update_info)
  cbot_test(test_tls LABELS network)
  cbot_test(test_http_client_net LABELS network)
  # The provider example of docs/storage-providers.md, compiled and run from the document itself.
  set(_doc ${CMAKE_CURRENT_SOURCE_DIR}/docs/storage-providers.md)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_doc})
  file(READ ${_doc} _doc_text)
  string(REGEX MATCH "<!-- example: test_storage_example -->\n```cpp\n(.*)\n```" _found "${_doc_text}")
  if(NOT _found)
    message(FATAL_ERROR "docs/storage-providers.md: the example block is missing")
  endif()
  file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/test_storage_example.cpp CONTENT "${CMAKE_MATCH_1}\n" @ONLY)
  add_executable(test_storage_example ${CMAKE_CURRENT_BINARY_DIR}/generated/test_storage_example.cpp)
  target_link_libraries(test_storage_example PRIVATE cbot_lib)
  cbot_warnings(test_storage_example)
  add_test(NAME test_storage_example COMMAND test_storage_example)
  cbot_compile_fail(sql_count EXPECT "SQL has 1 placeholder\\(s\\), 0 argument\\(s\\) given")
  # plan 4e probe P1 (tools/probes/phase4e/README.md): built on demand
  add_executable(probe_4e_method_ref EXCLUDE_FROM_ALL tools/probes/phase4e/method_ref.cpp)
  target_link_libraries(probe_4e_method_ref PRIVATE cbot_lib)
  cbot_compile_fail(manager_no_key EXPECT "exactly one \\[\\[=cbot::key\\]\\]")
  cbot_compile_fail(service_handler EXPECT "a service has no handlers")
  cbot_compile_fail(service_needs_module EXPECT "cannot take module 'm'")
  cbot_compile_fail(service_cycle EXPECT "services depend on each other in a cycle")
  cbot_compile_fail(service_run_token EXPECT "run\\(\\) takes no parameters")
  cbot_compile_fail(service_name_clash EXPECT "a module and a service are both named 'x'")
  cbot_compile_fail(service_and_module EXPECT "either a module or a service")
  cbot_compile_fail(everywhere_two_errors EXPECT "on::error\\(cbot::everywhere\\) in two modules")
  cbot_compile_fail(job_two_handlers EXPECT "has two on::job handlers")
  cbot_compile_fail(service_single_ref EXPECT "take cbot::remote<S>& instead of S&")
  cbot_compile_fail(service_remote_view EXPECT "not shard_transferable")
  cbot_compile_fail(manager_query_count EXPECT "SQL has 1 placeholder\\(s\\), 0 argument\\(s\\) given")
  cbot_compile_fail(text_args EXPECT "invalid_arg_id_in_format_string")
  add_subdirectory(bench)
  add_test(NAME check_ownership COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_ownership.sh")
  add_test(NAME cmake_cbot_has COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/cbot_has_test.cmake")
endif()
