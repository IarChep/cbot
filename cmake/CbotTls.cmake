# Libraries and definitions for the selected TLS backend, collected in the interface target
# cbot_tls_deps. Each backend is one function _cbot_tls_<name>; the selected one is called by name.
# The engine's module file itself is added in the top-level CMakeLists with WHEN tls:<name>.
include_guard(GLOBAL)

add_library(cbot_tls_deps INTERFACE)

function(_cbot_tls_schannel)
  cbot_add(cbot_tls_deps LIBS secur32 crypt32)
endfunction()

function(_cbot_tls_openssl)
  if(WIN32)
    set(OPENSSL_USE_STATIC_LIBS TRUE)  # MinGW: static archives; Linux: the distro's shared libssl
  endif()
  find_package(OpenSSL REQUIRED)
  cbot_add(cbot_tls_deps LIBS OpenSSL::SSL OpenSSL::Crypto)
  cbot_add(cbot_tls_deps WHEN windows LIBS crypt32 ws2_32 bcrypt)
endfunction()

function(_cbot_tls_mbedtls)
  # static archives: the packaged CMake targets point at DLL import libs
  find_library(MBEDTLS_LIB NAMES libmbedtls.a mbedtls REQUIRED)
  find_library(MBEDX509_LIB NAMES libmbedx509.a mbedx509 REQUIRED)
  find_library(MBEDCRYPTO_LIB NAMES libmbedcrypto.a mbedcrypto REQUIRED)
  cbot_add(cbot_tls_deps LIBS ${MBEDTLS_LIB} ${MBEDX509_LIB} ${MBEDCRYPTO_LIB})
  cbot_add(cbot_tls_deps WHEN windows LIBS ws2_32 bcrypt)
endfunction()

function(_cbot_tls_wolfssl)
  cbot_add(cbot_tls_deps LIBS wolfssl)  # built from deps/wolfssl
  cbot_add(cbot_tls_deps WHEN windows LIBS ws2_32 crypt32 advapi32)
endfunction()

cmake_language(CALL _cbot_tls_${CBOT_TLS_BACKEND})

string(TOUPPER ${CBOT_TLS_BACKEND} _cbot_tls_upper)
cbot_add(cbot_tls_deps DEFINES CBOT_TLS_${_cbot_tls_upper})

# CA bundle for engines that do not use the Windows store: MSYS2 prefix next to the compiler,
# else the usual distro locations
cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH _cbot_bin_dir)
cmake_path(GET _cbot_bin_dir PARENT_PATH _cbot_prefix_dir)
find_file(CBOT_DEFAULT_CA_FILE NAMES ca-bundle.crt ca-certificates.crt cert.pem
  PATHS "${_cbot_prefix_dir}/etc/ssl/certs" /etc/ssl/certs /etc/pki/tls/certs /etc/ssl NO_DEFAULT_PATH)
if(NOT CBOT_DEFAULT_CA_FILE)
  set(CBOT_DEFAULT_CA_FILE "")
endif()
cbot_add(cbot_tls_deps DEFINES CBOT_DEFAULT_CA_FILE="${CBOT_DEFAULT_CA_FILE}")
