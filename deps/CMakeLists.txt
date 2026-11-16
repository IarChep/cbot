# Third-party code, pinned as git submodules (git submodule update --init --depth 1).

# --- yyjson: a single C file ---
add_library(yyjson STATIC yyjson/src/yyjson.c)
target_include_directories(yyjson SYSTEM PUBLIC yyjson/src)

# --- wolfSSL: only when it is the selected TLS backend ---
cbot_has(_cbot_wolfssl tls:wolfssl)
if(_cbot_wolfssl)
  set(WOLFSSL_EXAMPLES no CACHE STRING "" FORCE)
  set(WOLFSSL_CRYPT_TESTS no CACHE STRING "" FORCE)
  set(WOLFSSL_SNI yes CACHE STRING "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  add_subdirectory(wolfssl EXCLUDE_FROM_ALL)
  # distro builds reject serial-0 certificates such as the Go Daddy G2 root that
  # api.telegram.org sends in its chain; this relaxes only that one RFC 5280 check
  target_compile_definitions(wolfssl PRIVATE WOLFSSL_ASN_ALLOW_0_SERIAL)
endif()
