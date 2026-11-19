// Included only from global module fragments of Windows-specific units.
#pragma once
// x86intrin.h first, outside extern "C": winnt.h otherwise includes it with C linkage,
// which clashes with the C++-linkage declarations inside `import std;`
#include <x86intrin.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
