# cbot — the library: event loop, sockets, TLS, HTTP, JSON, Telegram Bot API, storage, router.
# Builds and tests on its own; a bot uses it via add_subdirectory (see ../bot).
cmake_minimum_required(VERSION 4.0)
project(cbot_lib LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CbotProject)    # options, tags, cbot_add()/cbot_test(), toolchain, cbot_std
add_subdirectory(deps)  # yyjson, wolfSSL (submodules)
include(CbotTls)        # cbot_tls_deps for the selected backend
cbot_summary()

option(CBOT_BUILD_TESTS "Build the library's tests" ${PROJECT_IS_TOP_LEVEL})

# --- library ---
add_library(cbot_lib STATIC)
target_link_libraries(cbot_lib PUBLIC cbot_std cbot_tls_deps yyjson)

cbot_add(cbot_lib
  MODULES src/core/error.cppm
          src/core/log.cppm
          src/net/task.cppm
          src/net/loop.cppm
          src/net/socket.cppm
          src/http/message.cppm
          src/http/multipart.cppm
          src/http/client.cppm
          src/http/server.cppm
          src/tls/config.cppm
          src/tls/tls.cppm
          src/json/json.cppm
          src/tg/types.cppm
          src/tg/media.cppm
          src/tg/sent_message.cppm
          src/tg/keyboard.cppm
          src/tg/api_core.cppm
          src/tg/api.cppm
          src/tg/updates.cppm
          src/storage/storage.cppm
          src/storage/memory.cppm
          src/storage/redis.cppm
          src/bot/context.cppm
          src/bot/router.cppm
          src/bot/queue.cppm
          src/bot/tools.cppm
          src/prelude.cppm
  SOURCES src/net/loop.cpp
          src/http/message.cpp
          src/http/multipart.cpp
          src/http/client.cpp
          src/http/server.cpp
          src/tg/api.cpp
          src/tg/updates.cpp
          src/storage/redis.cpp
          src/bot/context.cpp
          src/bot/router.cpp
          src/bot/queue.cpp
          src/bot/tools.cpp)

cbot_add(cbot_lib WHEN windows
  MODULES src/net/win/iocp.cppm
  SOURCES src/net/win/loop_iocp.cpp src/net/win/socket_win.cpp
  LIBS    ws2_32 mswsock)
cbot_add(cbot_lib WHEN linux
  MODULES src/net/linux/epoll.cppm
  SOURCES src/net/linux/loop_epoll.cpp src/net/linux/socket_posix.cpp)

cbot_find(SQLITE3_LIB WHEN sqlite NAMES libsqlite3.a sqlite3)
cbot_add(cbot_lib WHEN sqlite
  MODULES src/storage/sqlite.cppm
  SOURCES src/storage/sqlite.cpp
  LIBS    ${SQLITE3_LIB}
  DEFINES CBOT_WITH_SQLITE)

cbot_add(cbot_lib WHEN tls:schannel MODULES src/tls/schannel.cppm)
cbot_add(cbot_lib WHEN tls:openssl  MODULES src/tls/openssl.cppm)
cbot_add(cbot_lib WHEN tls:mbedtls  MODULES src/tls/mbedtls.cppm)
cbot_add(cbot_lib WHEN tls:wolfssl  MODULES src/tls/wolfssl.cppm)

# --- test helpers (also used by bots' tests: `import cbot.testing;`) ---
add_library(cbot_testing STATIC EXCLUDE_FROM_ALL)
cbot_add(cbot_testing MODULES tests/testing.cppm tests/tg_fake.cppm LIBS cbot_lib)

# --- tests ---
if(CBOT_BUILD_TESTS)
  enable_testing()
  cbot_test(test_core)
  cbot_test(test_async)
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
  cbot_test(test_storage)
  cbot_test(test_redis)
  cbot_test(test_router)
  cbot_test(test_bot_api)
  cbot_test(test_queue)
  cbot_test(test_tools)
  cbot_test(test_tls LABELS network)
  cbot_test(test_http_client_net LABELS network)
  add_test(NAME cmake_cbot_has COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/cbot_has_test.cmake")
endif()
