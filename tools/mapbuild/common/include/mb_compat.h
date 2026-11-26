// Force included into every C++ map tool source.
// The tool sources are from Source SDK 2013, the headers are GMod's (patch-7).
#pragma once

#ifdef __cplusplus
// patch-7 only has vmin/vmax. Functions, not macros: some patch-7 headers #undef min
template <class A, class B>
inline auto min(A a, B b) -> decltype(a < b ? a : b) { return a < b ? a : b; }
template <class A, class B>
inline auto max(A a, B b) -> decltype(a > b ? a : b) { return a > b ? a : b; }
#endif

// GMod's x64 binaries live in bin/win64 (vbsp.exe has the string "bin\win64")
#ifndef PLATFORM_DIR
#define PLATFORM_DIR "\\win64"
#endif
#ifndef PLATFORM_BIN_DIR
#define PLATFORM_BIN_DIR "bin" PLATFORM_DIR
#endif
