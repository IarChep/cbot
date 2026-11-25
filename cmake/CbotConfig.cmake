# Build options, platform detection and the tag set that drives what gets built.
#
# Tags (CBOT_TAGS):
#   windows | linux        target OS
#   mingw                  MinGW toolchain
#   tls:<backend>          selected TLS engine: schannel | openssl | mbedtls | wolfssl
#   sqlite                 SQLite storage adapter enabled
#   postgres               PostgreSQL storage adapter enabled (libpq)
#   mysql                  MySQL/MariaDB storage provider enabled (MariaDB Connector/C)
#
# Query them with cbot_has(<out-var> <tag>...) — all tags must hold, "!tag" negates.
include_guard(GLOBAL)
include(${CMAKE_CURRENT_LIST_DIR}/CbotTags.cmake)

set(CBOT_TLS auto CACHE STRING "TLS backend: auto|schannel|openssl|mbedtls|wolfssl")
set_property(CACHE CBOT_TLS PROPERTY STRINGS auto schannel openssl mbedtls wolfssl)
option(CBOT_WITH_SQLITE "Build the SQLite storage adapter" ON)
option(CBOT_WITH_POSTGRES "Build the PostgreSQL storage adapter (needs libpq)" OFF)
option(CBOT_WITH_MYSQL "Build the MySQL/MariaDB storage provider (needs MariaDB Connector/C)" OFF)

# --- OS ---
if(WIN32)
  set(CBOT_OS windows)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(CBOT_OS linux)
else()
  message(FATAL_ERROR "cbot: unsupported OS '${CMAKE_SYSTEM_NAME}'")
endif()

# --- TLS backend: "auto" = what the OS ships ---
set(CBOT_TLS_BACKENDS schannel openssl mbedtls wolfssl)
set(_cbot_system_tls_windows schannel)
set(_cbot_system_tls_linux openssl)
if(CBOT_TLS STREQUAL "auto")
  set(CBOT_TLS_BACKEND ${_cbot_system_tls_${CBOT_OS}})
else()
  set(CBOT_TLS_BACKEND ${CBOT_TLS})
endif()
if(NOT CBOT_TLS_BACKEND IN_LIST CBOT_TLS_BACKENDS)
  message(FATAL_ERROR "cbot: unknown CBOT_TLS='${CBOT_TLS_BACKEND}' (expected: auto;${CBOT_TLS_BACKENDS})")
endif()

# --- tags ---
set(CBOT_TAGS ${CBOT_OS} tls:${CBOT_TLS_BACKEND})
if(MINGW)
  list(APPEND CBOT_TAGS mingw)
endif()
if(CBOT_WITH_SQLITE)
  list(APPEND CBOT_TAGS sqlite)
endif()
if(CBOT_WITH_POSTGRES)
  list(APPEND CBOT_TAGS postgres)
endif()
if(CBOT_WITH_MYSQL)
  list(APPEND CBOT_TAGS mysql)
endif()

function(cbot_summary)
  message(STATUS "cbot: os=${CBOT_OS} tls=${CBOT_TLS_BACKEND} compiler=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
  message(STATUS "cbot: tags=${CBOT_TAGS}")
endfunction()
